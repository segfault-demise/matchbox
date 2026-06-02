# MatchBox

**A multi-symbol mini-exchange and matching engine, in modern C++17.**

MatchBox is a from-scratch limit-order-book matching engine wrapped in the
machinery a real venue needs around it: a pre-trade risk gateway, position &
P&L accounting, a market-data layer, latency metrics, a deterministic
command journal with crash-recovery replay, and an agent-based market
simulator to drive it all. It is header-light, dependency-free (standard
library only), warning-clean under `-Wall -Wextra`, clean under
AddressSanitizer + UBSan, and covered by a 25-group test suite.

> Origin: this started as a senior-level code review of a production
> *Market-By-Order* book and grew into a full exchange simulator. The original
> review and the cleaned-up single-book refactor are preserved in
> `review/` for reference.

---

## Highlights

- **Full order-type matrix** — LIMIT, MARKET, STOP, STOP-LIMIT × GTC / DAY /
  IOC / FOK, plus post-only (maker-only) orders.
- **Self-trade prevention** — `cancel_resting`, `cancel_incoming`,
  `decrement_both`, applied inline during matching.
- **Two matching policies** — strict price-time **FIFO** and **pro-rata**
  (proportional allocation with time-priority tie-break) selectable per symbol.
- **Stop triggering with cascades** — stops fire off the last trade price and a
  triggered stop that trades can trigger further stops, handled with a
  re-entrancy guard.
- **FIX-style execution reports** — every state transition emits an
  `ExecReport` (accepted / trade / canceled / replaced / rejected / expired /
  triggered / stp_canceled); each fill produces a taker report, a maker report,
  and a public trade print.
- **Pre-trade risk** — max order qty, max notional, max position, price-band
  collar, per account.
- **Positions & P&L** — signed positions, average-cost accounting, realized and
  unrealized P&L.
- **Market data** — BBO, L2 depth, the trade tape, OHLCV candle construction,
  and session VWAP.
- **Deterministic journal + replay** — the input command stream is journaled;
  replaying it into a fresh exchange reproduces *byte-identical* state and event
  output. This is how real venues do crash recovery and golden-file regression.
- **Latency metrics** — a zero-allocation log-bucketed histogram with
  p50/p99/p999.
- **Agent-based simulator** — a re-quoting market maker plus noise traders over
  a random-walk fair value; fully seeded and reproducible.

---

## Architecture

```
                              ┌──────────────────────────────┐
   client command ───────────▶│           Exchange           │
   (new / cancel / amend)     │  - assigns monotonic OrderId  │
                              │  - shared Sequencer (clock)   │
                              └───────────────┬──────────────┘
                                              │
              ┌───────────────┬───────────────┼───────────────┬───────────────┐
              ▼               ▼               ▼               ▼               ▼
        ┌──────────┐   ┌────────────┐   ┌───────────┐   ┌──────────┐   ┌──────────┐
        │  Journal │   │ RiskEngine │   │ OrderBook │   │ Accounts │   │MarketData│
        │ (replay) │   │ (pre-trade)│   │ (matching)│   │  (P&L)   │   │ (candles)│
        └──────────┘   └────────────┘   └─────┬─────┘   └──────────┘   └──────────┘
                                              │ emits
                                  ExecReport stream  +  TradePrint tape
                                              │
                                      ┌───────┴────────┐
                                      ▼                ▼
                                  Accounts.on_fill   MarketData.on_trade
```

The `OrderBook` is the only component that touches matching; everything else
reacts to the `ExecReport` / `TradePrint` streams it produces. That clean seam
is what makes the engine independently testable and the whole system
replayable.

### Order book data structures

One source of truth per side:

- `std::map<Price, Level>` — price levels (best bid = last key, best ask =
  first key), giving ordered traversal for sweeps.
- each `Level` holds a `std::list<OrderId>` in time priority.
- `std::unordered_map<OrderId, Resting>` — O(1) lookup; each resting order
  caches its `std::list` iterator, so **cancel is O(1)** (no scan).

---

## Modules

| File | Responsibility |
|------|----------------|
| `types.h` | Price/Qty/id types, all enums, `ExecReport`, `TradePrint` |
| `order_book.{h,cpp}` | the matching engine: order types, TIF, STP, stops, FIFO + pro-rata |
| `risk.h` | pre-trade risk checks |
| `accounts.h` | positions and realized/unrealized P&L |
| `market_data.h` | BBO/L2 access, tape stats, VWAP, OHLCV candles |
| `metrics.h` | latency histogram with percentiles |
| `journal.h` | command journal, text (de)serialization, save/load |
| `exchange.{h,cpp}` | orchestrator: id assignment, routing, replay |
| `simulator.{h,cpp}` | agent-based market-flow generator |

---

## Build & run

Requires a C++17 compiler (tested on g++ 13).

```bash
make            # builds build/demo, build/sim, build/test
make test       # run the unit suite
make asan       # run the suite under AddressSanitizer + UBSan
make run-demo   # annotated feature walkthrough
make run-sim    # live market simulation + stats
```

or with CMake:

```bash
cmake -B build && cmake --build build && ctest --test-dir build
```

The simulation takes optional args: `./build/sim [steps] [seed]`.

---

## Sample output

`demo` walks through every feature with annotated output, e.g. an aggressive
sell sweeping multiple bid levels and trading at the *maker* prices:

```
== 2. Aggressive sell sweeps the bid (trades at maker prices) ==
    TRADE   ord#6 SELL 200 @ 100  (leaves 60) vs #2
    TRADE   ord#2 BUY  200 @ 100  (leaves 0) vs #6
    TRADE   ord#6 SELL 60 @ 100  (leaves 0) vs #3
    TRADE   ord#3 BUY  60 @ 100  (leaves 90) vs #6
```

`sim` runs the agent-based market and prints a dashboard:

```
== Order processing latency (in-engine, nanoseconds) ==
  count=129837  min=152  mean=791
  p50=128  p90=256  p99=2048  p999=4096  max=34489932

== Throughput ==
  129837 commands in 0.173s  = ~750k orders/sec
```

(Numbers are machine-dependent; the point is the methodology — percentiles, not
just the mean.)

---

## Design notes worth discussing

**Determinism / replay.** The engine has no wall-clock and no hidden state: a
shared `Sequencer` provides a logical clock and a monotonic sequence number,
and the `Exchange` assigns order ids monotonically. The journal records the
*input* command stream (not output state), so replaying the same stream into a
fresh exchange reproduces identical ids, identical book state, and an identical
event stream. The test suite asserts this on a 500-step simulation and across a
file round-trip.

**Trade-at-maker-price.** Crossing orders execute at the resting (maker) price,
not the aggressor's limit — the resting order set the price and earns the
price improvement. Verified by `trade_at_maker_price`.

**Self-trade prevention in the matching loop.** STP is evaluated per-maker as
the aggressor walks the book, with careful list-iterator handling so a
canceled maker is removed without invalidating the walk.

**Stop cascades.** Stops live in side-specific ordered maps and trigger off the
last trade price. Because firing a stop can produce trades that trigger more
stops, triggering is guarded against re-entrancy and re-checked until the book
settles.

**Pro-rata.** Within a level, incoming quantity is allocated proportionally
using `__int128` intermediate math to avoid overflow, with leftover lots handed
out in time priority — and `cancel_resting` STP is applied as a pre-filter.

**O(1) cancel.** Each resting order stores its position iterator into the
level's intrusive time-priority list, so cancel/replace never scans.

---

## Testing

`make test` runs 25 groups / 80+ assertions covering: FIFO and cross-level
priority, trade-at-maker-price, multi-level sweeps, market/IOC/FOK/post-only
semantics, all four STP modes, stop and stop-limit triggering, amend
priority rules, cancel auth, rejects, pro-rata proportionality, every risk
check, P&L on a round-trip, VWAP/candles, and journal-replay determinism
(in-memory and via file). The suite also passes clean under ASan + UBSan.

---

## Possible extensions

Iceberg / reserve orders; auction (call) phases with uncross; multiple
price-improvement rules; an order-gateway protocol (binary or FIX) with a
network front-end; a lock-free SPSC ring between gateway and matcher; an
ncurses live book view; market-data conflation / snapshots-plus-deltas.

---

*Built as a portfolio project to demonstrate exchange microstructure, careful
C++ data-structure design, and a testable, deterministic, replayable system.*
