# Limit order book and matching engine

A price-time priority matching engine in C++20, header only, no dependencies. It is tested
three ways: unit tests, a differential fuzz test against a second simple implementation,
and a replay of a real trading day checked against the exchange's own book.

## Results

Apple M4 Pro, one core, `clang++ -O2`.

**Real data.** One full day of Nasdaq messages for AMZN (21 June 2012, LOBSTER sample,
269,747 events) replayed through the engine:

| | |
|---|---|
| Throughput | 39.4 million messages a second (the whole day in 6.8 ms) |
| Latency per message | p50 41 ns, p99 83 ns, p99.9 125 ns |
| Book equals the exchange's book after the message | 269,732 of 269,747 rows (99.994%) |
| Best bid and ask equal | 269,745 of 269,747 rows (99.999%) |
| Executions that filled the same order the exchange filled | 8,171 of 8,974 (34 filled a different order, 769 filled orders from before the file) |

The exchange does not tell the engine which order to fill. The replay sends an incoming
order of the executed size and the engine picks the resting order by price-time priority.
In 8,171 cases it picked the order the exchange reports. Another 769 executions hit orders
that were resting before the file starts, which have no id to compare.

**Synthetic flow.** Five million operations (50% new orders, 44% cancels, 3% reductions,
3% market orders), two million trades:

| Book | Million ops/s | p50 ns | p99 ns | p99.9 ns |
|---|---|---|---|---|
| Fast: sorted level vector, pooled orders, flat hash map | 39.9 | 41 | 125 | 167 |
| Reference: `std::map` of `std::list` | 17.0 | 42 | 416 | 708 |

The median is the resolution of the clock on this machine (41 ns), so the real median is
lower than that. The gain of the fast book is in the tail: p99 is 3.3 times lower.

## Design

```
include/lob/types.hpp           Side, Trade, LevelView
include/lob/book.hpp            the fast book
include/lob/id_map.hpp          order id -> slot: open addressing, linear probing, backward-shift delete
include/lob/reference_book.hpp  the simple book used as a test oracle
src/replay.cpp                  LOBSTER replay and verification
src/bench.cpp                   synthetic benchmark
tests/test_book.cpp             30 unit tests, each run against both books
tests/fuzz.cpp                  differential fuzz test
```

- **Levels.** Each side is a vector of price levels sorted with the best price at the
  back. Real order flow is concentrated within a few levels of the best price, so finding,
  adding and removing a level almost always touches the end of one contiguous array. The
  lookup scans eight levels from the back, then falls back to binary search.
- **Orders.** One pooled array. Each level is a FIFO queue linked by 32-bit indices into
  the pool. No allocation per order, and cancel is O(1) once the level is found.
- **Ids.** A flat open-addressing hash map from order id to pool slot, with backward-shift
  deletion so there are no tombstones to slow lookups down over a long session.
- **Operations.** Limit orders (good-till-cancel, immediate-or-cancel, fill-or-kill),
  market orders, cancel, reduce (keeps queue position), replace (loses it). Trades execute
  at the resting order's price. Prices are integer ticks and may be negative.

## How it is tested

- **Unit tests.** 14 behaviours (priority, partial fills, each order type, queue order
  after a cancel in the middle, negative prices) run against both books, plus tests of the
  hash map and of slot reuse.
- **Differential fuzz.** Random order flow goes to both books. After every operation the
  return value, the trades and the top three levels must be identical; the whole book is
  compared every 1,000 operations. `make test` runs 900,000 operations over three seeds.
- **Sanitizers.** `make sanitize` runs the unit tests and the fuzz test under
  AddressSanitizer and UndefinedBehaviorSanitizer.
- **Real data.** `build/replay` exits non-zero if the top of the book matches the file on
  fewer than 99% of rows or more than 1% of executions hit the wrong order.

The build uses `-Wall -Wextra -Wpedantic -Wconversion -Werror`.

## What the replay has to work around

Two properties of the LOBSTER files, both handled in `src/replay.cpp` and both counted in
its output:

- Orders resting before the file starts never appear as new orders. Each opening price
  level gets one stand-in order.
- The files cover ten levels a side, and events deeper than level ten are not recorded. So
  the engine's book beyond the visible window goes stale. When a level comes into the
  window from beyond it, the file's version replaces the engine's (9,464 times in the
  day). Levels already inside the window are never touched before the comparison.

My first version ignored the second point and matched the file on 2.8% of rows. The
engine was right; my model of the data was wrong.

The 15 rows that still differ and the 34 executions that hit a different order all involve
a stand-in order, where the engine does not know the true queue order.

## Build and run

```
make test                 # unit tests and fuzz
make sanitize             # the same under ASan and UBSan
make bench                # synthetic benchmark
sh scripts/get_data.sh    # download the AMZN sample day (72 MB) into data/
make build/replay && ./build/replay data/AMZN_2012-06-21_message_10.csv data/AMZN_2012-06-21_orderbook_10.csv
```

Needs a C++20 compiler and make. The saved output of the last runs is in `results/`.

## Limits

- Single threaded, one instrument per book. No network layer, no persistence, no
  self-trade prevention, no auctions, no hidden or pegged orders.
- Latency is measured with `steady_clock` on a laptop, not with cycle counters on an
  isolated core. The worst case is dominated by the operating system.
- The level vector is O(levels) for an insert far from the best price. That is the right
  trade for equity-like flow and the wrong one for a book with activity spread over
  thousands of levels.
- The data is one stock on one day in 2012.

## Data

LOBSTER sample files (https://lobsterdata.com), AMZN, 21 June 2012, ten levels. Not stored
in this repository; `scripts/get_data.sh` downloads a public mirror.
