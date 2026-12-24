# RESULTS

Machine: Apple M5 Pro, 15 cores, 24 GB, macOS 27.2.1, Apple clang 21.0.0, Python 3.12.13 (uv), cmake 4.5.2 +
ninja. Date: 2026-12-21. Sweeps run on 4 threads (`--threads 4`). Replays are deterministic (same inputs,
same output); the C++ replay processes ~0.93 M LOBSTER events/s per thread.

## Data (cached under `~/.cache/spo26/datasets/n1/`, never in the repo)

| source | what | how obtained |
|---|---|---|
| LOBSTER AMZN, MSFT 2012-06-21, level 10 | true L3: message file (add / partial cancel / delete / visible exec / hidden exec / halt, with order ids, ns timestamps) + orderbook file (10 levels after every message) | `lobsterdata.com/info/DataSamples.php` is now a React app that gates the zips behind an academic-e-mail request form; byte-identical copies live in public GitHub repos as Git-LFS objects: `kpetridis24/lobsim` (AMZN), `Clydexy/Distributed-DeepLOB` (MSFT), fetched by `scripts/fetch_data.sh`. AAPL/GOOG/INTC mirrors found were truncated or missing. |
| Bitstamp BTC-USD live | true L3: `live_orders_btcusd` (order_created / changed / deleted with ids) + `live_trades_btcusd`, plus REST `order_book?group=2` snapshots (every order with its id) every 5 min | `scripts/record_bitstamp_l3.py`, recorded 2026-12-21 07:33-07:45 IST. The recorder stalled after 11.5 min (socket stopped delivering; killed), so the window is 687 s, not the 20 min intended. |
| Binance BTCUSDT live | L2: `btcusdt@depth@100ms` diffs + `btcusdt@trade`, REST `depth?limit=1000` snapshots every 5 min | `scripts/record_binance_l2.py`, 2026-12-21 07:08-07:32 IST (1409.7 s). Binance publishes no L3 / order-id feed, so this data is "Binance L2 diffs + trades". |
| Binance BTCUSDT aggTrades 2026-12-19 | real full-day trades | `data.binance.vision` daily zip |
| Coinbase Exchange `full` channel | (not used) | the `full` / `level3` websocket channels now require authentication ("level2, level3, and full channels now require authentication"); only the REST level-3 snapshot is still public, which is useless without the stream. |

### Latency sweep, pooled over the ns-resolution LOBSTER sessions (n = 12)

| latency (us) | PnL (USD) | latency cost = PnL(10us) - PnL(L) (USD) | cost as % of 10us spread capture |
|---:|---:|---:|---:|
| 10 | -2493 | 0 | 0% |
| 16 | -2494 | 1 | 0% |
| 26 | -2316 | -177 | -15% |
| 42 | -2365 | -128 | -11% |
| 68 | -2640 | 148 | 13% |
| 110 | -3068 | 576 | 50% |
| 178 | -3636 | 1143 | 100% |
| 288 | -3472 | 979 | 85% |
| 465 | -2825 | 333 | 29% |
| 750 | -2780 | 287 | 25% |
| 1200 | -2976 | 483 | 42% |
| 1950 | -3598 | 1105 | 96% |
| 3100 | -4031 | 1538 | 134% |
| 5000 | -3419 | 926 | 81% |

### Per feed

| feed | sessions | PnL 10us | PnL 5ms | latency cost at 5ms, % of spread capture | stale-quote crossings 10us -> 5ms | knee (50% of 5ms cost) | timestamp resolution |
|---|---:|---:|---:|---:|---:|---:|---|
| Binance BTCUSDT live L2 diff+trades (100 ms) | 2 | -65 | -66 | 39% | 5.9% -> 5.9% | 3544 us | 0.1 s |
| Bitstamp BTC-USD live L3 (ms) | 1 | -10 | -16 | -290% | 3.5% -> 20.3% | 2314 us | 0.001 s |
| LOBSTER AMZN 2012-06-21 (L3, ns) | 6 | -2432 | -3208 | 76% | 2.2% -> 6.9% | 97 us | 1e-09 s |
| LOBSTER MSFT 2012-06-21 (L3, ns) | 6 | -60 | -211 | 113% | 0.8% -> 7.5% | 75 us | 1e-09 s |

### PnL attribution per session at 10 us (USD)

| session | PnL | spread capture | adverse selection (2 s) | inventory cost | fees | fills | kills (inv/dd/stale) | max abs inventory |
|---|---:|---:|---:|---:|---:|---:|---|---:|
| lobster_AMZN/AMZN@09:30 | -711 | 109 | -779 | -67 | 26 | 241 | 1 (0/0/1) | 349 |
| lobster_AMZN/AMZN@10:30 | -923 | 233 | -678 | -516 | 37 | 276 | 0 (0/0/0) | 410 |
| lobster_AMZN/AMZN@11:30 | -297 | 187 | -474 | -30 | 21 | 162 | 0 (0/0/0) | 637 |
| lobster_AMZN/AMZN@12:30 | -299 | 93 | -132 | -266 | 6 | 93 | 1 (0/0/1) | 379 |
| lobster_AMZN/AMZN@13:30 | -34 | 174 | -362 | 134 | 20 | 160 | 2 (0/0/2) | 481 |
| lobster_AMZN/AMZN@14:30 | -168 | 218 | -348 | -53 | 15 | 125 | 0 (0/0/0) | 366 |
| lobster_MSFT/MSFT@09:30 | 61 | 48 | -69 | 56 | 26 | 141 | 0 (0/0/0) | 209 |
| lobster_MSFT/MSFT@10:30 | -71 | 24 | -34 | -71 | 11 | 63 | 0 (0/0/0) | 200 |
| lobster_MSFT/MSFT@11:30 | -18 | 24 | -45 | -8 | 11 | 55 | 0 (0/0/0) | 161 |
| lobster_MSFT/MSFT@12:30 | -33 | 12 | -24 | -26 | 6 | 31 | 0 (0/0/0) | 100 |
| lobster_MSFT/MSFT@13:30 | 17 | 8 | -15 | 20 | 4 | 21 | 0 (0/0/0) | 100 |
| lobster_MSFT/MSFT@14:30 | -17 | 18 | -29 | -14 | 9 | 49 | 0 (0/0/0) | 100 |
| bitstamp_BTCUSD/BITSTAMP_BTCUSD@01:59 | -10 | -2 | -1 | 1 | -9 | 169 | 0 (0/0/0) | 1135168 |
| binance_BTCUSDT/BINANCE_BTCUSDT@01:38 | -25 | 1 | -6 | -1 | -20 | 1286 | 3 (3/0/0) | 11006448 |
| binance_BTCUSDT/BINANCE_BTCUSDT@01:50 | -39 | 1 | -8 | -2 | -31 | 2586 | 1 (1/0/0) | 36000000 |

### Fill probability vs queue-ahead at placement (10 us)

**Binance (pro-rata queue, L2)**

| queue ahead / quote size | placements | filled | P(fill) |
|---|---:|---:|---:|
| 0 | 11981 | 163 | 0.014 |
| (0,0.5] | 680 | 14 | 0.021 |
| (0.5,1] | 57 | 0 | 0.000 |
| (1,2] | 37 | 2 | 0.054 |
| (2,4] | 182 | 6 | 0.033 |
| (4,8] | 151 | 3 | 0.020 |
| (8,16] | 226 | 5 | 0.022 |
| (16,32] | 252 | 4 | 0.016 |
| (32,64] | 165 | 5 | 0.030 |
| (64,128] | 95 | 18 | 0.190 |
| >128 | 834 | 114 | 0.137 |

**Bitstamp (exact queue, L3)**

| queue ahead / quote size | placements | filled | P(fill) |
|---|---:|---:|---:|
| 0 | 4844 | 138 | 0.029 |
| (0,0.5] | 3 | 1 | 0.333 |
| (0.5,1] | 3 | 1 | 0.333 |
| (1,2] | 21 | 5 | 0.238 |
| (2,4] | 4 | 1 | 0.250 |
| (4,8] | 5 | 1 | 0.200 |
| (8,16] | 24 | 9 | 0.375 |
| (16,32] | 9 | 1 | 0.111 |
| (32,64] | 11 | 1 | 0.091 |
| (64,128] | 26 | 4 | 0.154 |
| >128 | 8 | 1 | 0.125 |

**LOBSTER (exact queue, L3)**

| queue ahead / quote size | placements | filled | P(fill) |
|---|---:|---:|---:|
| 0 | 33125 | 867 | 0.026 |
| (0,0.5] | 5494 | 6 | 0.001 |
| (0.5,1] | 4506 | 12 | 0.003 |
| (1,2] | 3976 | 13 | 0.003 |
| (2,4] | 1796 | 2 | 0.001 |
| (4,8] | 605 | 9 | 0.015 |
| (8,16] | 318 | 15 | 0.047 |
| (16,32] | 268 | 8 | 0.030 |
| (32,64] | 365 | 28 | 0.077 |
| (64,128] | 1577 | 80 | 0.051 |
| >128 | 2993 | 122 | 0.041 |

### Book reconstruction checks

| check | result |
|---|---|
| LOBSTER AMZN level-10, rebuilt book vs orderbook file after every message | 269748 rows, windowed all-10-levels match 100.000%, top-of-book 100.000% (strict, no resync: all levels 93.38%, L1 100.000%); 19677 window resyncs, 12788 pre-session-id events, 842356 rows/s |
| LOBSTER MSFT level-10, rebuilt book vs orderbook file after every message | 668765 rows, windowed all-10-levels match 100.000%, top-of-book 100.000% (strict, no resync: all levels 99.76%, L1 100.000%); 1590 window resyncs, 4559 pre-session-id events, 926933 rows/s |
| Binance L2 diffs applied from REST snapshot 105762970714 to 105763167337 vs the later snapshot (top 200 levels/side) | 400/400 levels equal, wrong 0, missing 0, extra 0, best bid/ask True/True (114668 level updates) |
| Binance L2 diffs applied from REST snapshot 105763167337 to 105763354108 vs the later snapshot (top 200 levels/side) | 400/400 levels equal, wrong 0, missing 0, extra 0, best bid/ask True/True (105630 level updates) |
| Binance L2 diffs applied from REST snapshot 105763354108 to 105763589257 vs the later snapshot (top 200 levels/side) | 400/400 levels equal, wrong 0, missing 0, extra 0, best bid/ask True/True (130727 level updates) |
| Binance L2 diffs applied from REST snapshot 105763589257 to 105763779853 vs the later snapshot (top 200 levels/side) | 400/400 levels equal, wrong 0, missing 0, extra 0, best bid/ask True/True (111204 level updates) |
| Bitstamp L3 (order ids) applied from snapshot @654 to @124905 vs the later REST group=2 snapshot | 8006/8006 orders equal by id/price/size, wrong 0, missing 0, extra 2, best bid/ask True/True (124251 events) |
| Bitstamp L3 (order ids) applied from snapshot @124905 to @280479 vs the later REST group=2 snapshot | 7977/7977 orders equal by id/price/size, wrong 0, missing 0, extra 0, best bid/ask True/True (155574 events) |

### Event counts

| source | events | window | events/day |
|---|---:|---|---:|
| LOBSTER AMZN 2012-06-21 L3 messages | 269748 | full trading day (6.50 h) | 269748 per trading day |
| LOBSTER MSFT 2012-06-21 L3 messages | 668765 | full trading day (6.50 h) | 668765 per trading day |
| Binance BTCUSDT live L2 diff level-updates + trades (depth@100ms + trade) | 551389 (497080 level updates, 54309 trades) | 23.5 min recorded | 33.8 M/day extrapolated |
| Bitstamp BTC-USD live L3 (order add/change/delete/exec by id) | 320454 | 11.5 min recorded | 40.3 M/day extrapolated |
| Binance BTCUSDT aggTrades BTCUSDT-aggTrades-2026-12-19.csv (real, full day) | 1008437 aggregated trades | 24 h | 1008437 per day |

## Commands that produced the numbers

```
make build && make test                       # 16/16 C++ tests, 2/2 pytest
bash scripts/verify_all.sh > results/verification.json
make sweep                                    # results/sweeps/*_summary.csv, *_fillprob.csv (exact flags in the Makefile)
PYTHONPATH=python .venv/bin/python -m mmlab.analysis results   # plots + results/summary.json
```

Strategy configuration used in the sweeps (`StrategyConfig` defaults unless noted): gamma 300, tau 30 s,
spread multiplier 1.0 (AMZN, BTC) / 0.5 (MSFT, a one-tick-spread stock never fills unless it joins the
touch), microprice weight 0, post-fill cooldown 500 ms, decision every 100 ms or on any top-of-book
change, requote threshold 1 tick, quote size 100 shares / 0.01 BTC, max inventory 10 quotes, drawdown
limit 2% of max position notional, stale feed 10 s (LOBSTER) / 5 s (crypto), VPIN widen 0.6 / pull 0.85,
adverse-selection horizon 2 s, warm-up 60 s per session. Fees: NASDAQ add/remove (-0.20c / +0.30c per
share) for LOBSTER, Binance VIP9 (1.2 / 2.4 bps) for both crypto feeds (a VIP0 run is included for
reference: at 10 bps maker the fee alone, -$253 over 3,924 fills, is 100x the spread capture).

## Measured values

* events/day: 269,748 (AMZN) and 668,765 (MSFT) L3 messages per trading day on the LOBSTER sample;
  40.3 M/day Bitstamp L3 events and 33.8 M/day Binance L2-diff+trade events, both **extrapolated** from
  short recordings (11.5 min and 23.5 min, Monday early UTC, a quiet period); 1,008,437 real aggregated
  trades on Binance BTCUSDT on 2026-12-19. A figure of about 40 M events/day applies only
  to the Bitstamp L3 and Binance L2 feeds, not to any Binance L3 data.
* Latency sweep: pooled over the 12 LOBSTER sessions (the only feeds whose timestamps
  resolve microseconds), PnL fell 37% from -$2,493 at 10 us to -$3,419 at 5 ms; the latency cost at 5 ms
  ($926) is 81% of the 10 us spread capture ($1,148). The cost is within noise of zero up to 42 us
  (-15%..+13%), is 50% of the 5 ms cost at **y = 97 us** (bootstrap over sessions: median 99 us, 10-90%
  80-358 us) and 100% at 178 us, then stays high but noisy (29%-134%) because each latency produces a
  different fill path and the inventory mark-to-market is path dependent. 12 of 12 sessions have lower
  PnL at 5 ms than at 10 us. On the two crypto feeds nothing changes below ~1 ms because Bitstamp
  timestamps are milliseconds and Binance diffs are 100 ms batches, so sub-ms latency is not resolvable
  there (reported, not pooled).
* Replayed sessions: 15 sessions in total = 12 LOBSTER hourly sessions (6 per symbol, 09:30-15:30;
  the last 30 min of the day is dropped as a half window) + 2 Binance 11.7 min windows + 1 Bitstamp 11.5
  min window; 14 latencies each = 210 replays. Kill switch: 8 activations at 10 us (4 inventory, 4
  stale-feed, 0 drawdown), 112 over all 210 replays.

## Caveats

1. **The strategy is not profitable** on this data at any latency: adverse selection over 2 s
   (AMZN: ~-$2,770 over 6 sessions vs +$1,015 spread capture) dominates. The latency frontier is
   therefore reported as a *cost* relative to the 10 us run and as a share of spread capture, not as a
   drop of a positive PnL. Making the maker profitable (signals, smarter queue management) was out of
   scope for the time box.
2. **In-sample tuning.** Spread multiplier, gamma, cooldown and microprice weight were chosen on a
   3-hour grid of the same two LOBSTER days (3 windows, 10 us and 5 ms); the chosen config then ran on
   the full days. There is no out-of-sample day.
3. **LOBSTER level-10 files are incomplete below the window**: messages that only touch levels deeper
   than 10 are absent, so a level that leaves the window can be cancelled silently. The reconstruction
   proof is therefore *windowed*: levels that were visible on the previous row must match exactly
   (100.000% of 938,513 rows, both symbols, all 10 levels), levels that re-enter are resynced from the
   orderbook row (19,677 / 1,590 resyncs). Without any resync the full-10-level match is 93.4% (AMZN) /
   99.8% (MSFT) and the top of book 100%. The replay uses the same oracle. 12,788 / 4,559 events refer to
   pre-session order ids (phantom depth).
4. **Fill model assumptions**: no market impact (our fills do not change the recorded flow); a trade at
   a worse price on our side fills us for its size; an incoming order crossing our price fills us; a quote
   that lands crossing the book is a taker fill of the full quote; fills at our level occur only once the
   queue ahead is exhausted (conservative). L2 (Binance) queue-ahead is pro-rata for cancels.
5. **Short live recordings** at a quiet time of day (Monday 01:38-02:15 UTC); the per-day
   extrapolations are linear and will undercount busy sessions. The Bitstamp recorder stalled at 11.5
   min.
6. Latency is applied to our actions only, as one-way exchange-time delay; feed latency and
   queueing at the gateway are not modelled. Timestamps: LOBSTER ns, Bitstamp us-field with ms
   resolution, Binance ms (100 ms batches).
7. Fill-probability curves are per placement (we requote often, so most placements are short-lived and
   P(fill) is small: 2.4% at zero queue-ahead on LOBSTER); the Bitstamp curve has 169 placements and
   wide intervals.
