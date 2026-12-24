# Queue-aware market maker on replayed L3 order-book data

C++20 limit-order-book reconstruction + latency-aware strategy replay, with a Python (uv) analysis
package. Everything measured here runs on real data: the free LOBSTER sample day (NASDAQ L3 messages
with order ids, 2012-06-21, AMZN and MSFT), a live Bitstamp BTC-USD L3 recording (order ids), a live
Binance BTCUSDT L2-diff + trade recording and one full day of Binance aggTrades. Numbers, commands
and caveats are in [RESULTS.md](RESULTS.md).

## What it does

```
feeds (LOBSTER csv | normalised csv from scripts/convert_*.py)
   -> Book (L3: order-id map + price levels, phantom depth for pre-session orders; L2: levels)
   -> Replay engine (ns exchange clock; our quote/cancel decisions land `latency` ns later;
                     queue-ahead tracking per resting order; fill rules; PnL attribution; kill switch)
   -> Avellaneda-Stoikov quoting (online sigma, kappa; inventory skew; VPIN gating; fee tiers)
   -> CSV per (session x latency)  ->  python/mmlab: plots + summary.json
```

* **Book** (`cpp/include/mm/book.hpp`): add / reduce / delete / execute / change by order id, or
  absolute level sets for L2. Every known order carries an arrival index, so "is this order ahead of
  mine" is exact. LOBSTER files have no opening snapshot and a level-k file only carries messages that
  touch the top k levels, so depth that was resting before the file starts (or that left the window)
  is kept as *phantom* quantity; `mm::WindowResync` uses the orderbook rows as a depth-window oracle
  and flags any level that stayed visible and disagrees.
* **Replay** (`cpp/src/replay.cpp`): events are processed in exchange time. A decision taken at `t`
  takes effect at `t + latency`; everything the market does in between can hit the stale quote. Our
  order joins the back of its level (`queue_ahead` = resting quantity there). Queue-ahead decreases by
  executions at the level and by cancels of orders that arrived before ours (exact with order ids;
  pro-rata for L2, where trades seen on the trade stream are attributed before cancels). We fill when
  executions at our price exhaust the queue ahead, when a trade prints at a worse price on our side (the
  aggressor would have hit us first), or when an order is added that crosses our price. A quote that
  lands crossing the book because the market moved during the latency becomes a taker fill.
* **Strategy** (`cpp/src/strategy.cpp`): reservation price `mid - q*gamma*sigma^2*tau`, spread
  `gamma*sigma^2*tau + (2/gamma) ln(1 + gamma/kappa)` (Avellaneda-Stoikov), in fractional-return units
  so one `gamma` works for a $30 stock and a $46k coin. `sigma` is an EWMA of sampled mid changes;
  `kappa` is refit every 500 executions from the exponential decay of execution counts vs distance
  from the mid. VPIN (volume-synchronised probability of informed trading, 50 volume buckets of 1/50 of
  session volume) widens the spread above 0.6 and pulls quotes above 0.85. A post-fill cooldown keeps
  the quote from being run over twice in a sweep. Fee tiers: Binance VIP0..VIP9, NASDAQ add/remove,
  Coinbase. Kill switch: max inventory, max drawdown (2% of max position notional), stale feed, each
  with a cooldown; it pulls quotes and flattens at the touch.
* **Attribution**: per fill, spread capture = (mid - price) x signed qty; adverse selection = (mid 2 s
  after the fill - mid at fill) x signed qty; fees from the tier; inventory cost = the remainder of the
  mark-to-market PnL (carry beyond the 2 s horizon and flattening). The identity is asserted in a test.
* **Fill probability vs queue-ahead**: every placement is bucketed by `queue_ahead / quote size` at
  the moment it rests; the outcome (any fill before we cancel it) gives an empirical fill curve.

## Build, test, reproduce (5 commands)

```
make build                 # cmake + ninja, Release, googletest fetched by CMake
make test                  # 16 C++ tests (book, queue tracking, strategy, LOBSTER row-by-row proof) + pytest
make data                  # LOBSTER sample day via GitHub-LFS mirrors + Binance aggTrades day (~280 MB)
make record                # ~25 min: live Binance L2 + Bitstamp L3 recordings, then conversion
make results               # verification JSON, latency sweeps on 4 threads, plots + summary.json
```

Single runs: `./cpp/build/mm replay --lobster <msg.csv> --book <orderbook.csv> --latency-us 100
--start-sec 36000 --end-sec 39600` or `./cpp/build/mm sweep ... --latencies-us 10,100,1000 --split-sec 3600`.

## Results summary

Details and caveats are in [RESULTS.md](RESULTS.md). **The strategy loses money at every latency tested**, so these results measure the cost of latency, not a profitable strategy.

- Order book rebuilt from LOBSTER NASDAQ L3 data (AMZN, MSFT, 2012-06-21), a Bitstamp L3 recording (11.5 min) and a Binance L2 recording (23.5 min).
- LOBSTER match: 100% on all 10 levels **when the book is resynchronised from the LOBSTER orderbook file**, needed because level-10 data omits activity outside the window. Without resync: AMZN 93.38%, MSFT 99.76% across all levels; 100% at the best price for both.
- Latency sweep over 12 LOBSTER sessions, 10 us to 5 ms: PnL went from -$2,493 to -$3,419, but not steadily. The half-cost point of 97 us is uncertain (bootstrap range 80-358 us).
- Strategy settings were tuned on the same two LOBSTER days that are reported; there is no out-of-sample day.
- The figures above apply latency to outgoing orders only. A market-data delay can now be added (see Updates).
- Fill probability does not fall smoothly as the queue ahead grows. This has not been explained.

## Updates

Original project by Shubhanshu Mishra. Changes in this copy (December 2026):

### Problems before and their effect

| Problem before | Effect | Now |
|---|---|---|
| `std::max` mixed two integer types | The project did not compile with GCC on Linux | Builds |
| Only order latency was modelled | The effect of slow market data could not be measured | `--feed-latency-us` adds it |
| The 100% book match did not say it used the answer file to resynchronise | Accuracy looked better than the 93.38% AMZN figure without it | Both figures are shown |
| The 97 us latency figure was given without its uncertainty | A noisy result looked precise | The range and uneven curve are stated |
| In-sample tuning was mentioned only deep in `RESULTS.md` | A reader of the README could miss that there is no out-of-sample test | Stated in the results summary |

### Details

**Code**

- **Market-data latency.** New `--feed-latency-us` option (`ReplayConfig::feed_latency_ns`, default 0). A decision uses the book as it was that long before the order is sent. Own fills are still known immediately. Because of this, feed and order delay simply add up for quotes.
- **Linux build fix.** `std::max` mixed `long` and `long long` in `replay.cpp`, so GCC would not compile it.
- Added a test for the new latency option.
- Added CI (`.github/workflows/ci.yml`): build, tests, data download and latency sweeps on Ubuntu 24.04.

**Documentation**

- Replaced the previous summary bullets with a results summary that states its limits.
- The 100% book match now says it depends on resynchronisation, with the figures without it.
- The 97 us latency figure now shows its uncertainty and that PnL does not fall steadily.
- Noted the in-sample tuning, the short live recordings and the unexplained fill curve.
- Removed resume wording from `RESULTS.md`.

**How these changes were checked**

- Linux CI: 17 C++ tests (including the full-day LOBSTER checks) and 2 Python tests pass.
- With no feed delay, the AMZN and MSFT sweep summaries are identical to the published ones.

**Effect of market-data delay** (PnL in USD, pooled over 12 LOBSTER sessions)

| order latency | no feed delay | 100 us | 1,000 us |
|---:|---:|---:|---:|
| 10 us | -2,493 | -3,068 | -3,471 |
| 110 us | -3,068 | -3,354 | -3,450 |
| 465 us | -2,825 | -2,951 | -2,971 |
| 1,950 us | -3,598 | -3,681 | -3,976 |
| 5,000 us | -3,419 | -3,233 | -3,234 |

Delay usually makes results worse at low order latency, but not at every point. The differences are of similar size to the noise between neighbouring latencies, and the data is one day.

## Design notes (why)

* **Why VPIN for adverse-selection gating.** Order flow toxicity is what a maker pays for; VPIN
  measures it from the data a maker already has (signed executed volume) with no model fit, and in
  volume time, so it adapts across a $30 stock and BTC. The replay reports how often it widened/pulled.
* **How fill probability is estimated from queue-ahead.** Not a model: each resting order's
  queue-ahead is tracked event by event (executions at the level and cancels of orders with an earlier
  arrival index; LOBSTER pre-session orders are phantom depth that is also ahead of us), and the curve is
  the fraction of placements in each queue-ahead bucket that got any fill before we cancelled.
* **Why phantom depth and window resync.** LOBSTER level-10 files are provably incomplete below the
  window (a level that leaves it can be cancelled silently); without the oracle, stale deep levels
  surface at the top within minutes. The strict (no resync) match rate is reported alongside.
* **Latency semantics.** One-way, applied to our outbound actions only (the feed is assumed to be
  seen at exchange time); the adversarial part is that the exchange keeps trading against our stale
  quote until the cancel/replace lands.

## Layout

`cpp/` library + `apps/mm.cpp` CLI (`verify-lobster`, `verify-snapshot`, `count`, `replay`, `sweep`),
`cpp/tests/` googletest, `python/mmlab/` analysis, `scripts/` data fetch / recorders / converters /
verification, `results/` plots, sweep CSVs, `summary.json`, `verification.json`.
