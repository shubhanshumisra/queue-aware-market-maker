#pragma once
#include <array>
#include <optional>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "book.hpp"
#include "strategy.hpp"
#include "feeds.hpp"
#include "types.hpp"

namespace mm {

struct ReplayConfig {
    FeedMeta meta;
    StrategyConfig strat;
    Ts latency_ns = 10'000;        // strategy->exchange one-way latency: decisions take effect this much later
    Ts feed_latency_ns = 0;        // exchange->strategy delay: a decision uses the book as of this long before it is sent
    Ts session_start = 0;          // quote only inside [start, end); events before build the book
    Ts session_end = INT64_MAX;
    Ts warmup_ns = 60'000'000'000; // no quoting for this long after session_start (estimators warm up)
    bool keep_fills = false;
    Ts equity_sample_ns = 0;       // >0: record (ts, equity) every so often
    // Test hook: quote these fixed prices instead of the Avellaneda-Stoikov decision
    std::optional<Price> fixed_bid, fixed_ask;
    // LOBSTER only: orderbook rows (one per message) used as the depth-window oracle, see verify.hpp
    const std::vector<LobsterRow>* oracle_rows = nullptr;
    int oracle_levels = 10;
};

// Empirical fill probability vs queue-ahead-at-placement, bucketed by queue_ahead / quote_qty.
struct FillProbBuckets {
    static constexpr int N = 11;
    static const std::array<double, N - 1>& edges();  // 0.5,1,2,4,...; bucket 0 = exactly 0 queue ahead
    std::array<int64_t, N> placements{}, filled{};
    std::array<double, N> time_to_fill_sum{};  // seconds, over filled placements
    static int bucket(double ratio);
};

struct ReplayResult {
    std::string session;
    Ts latency_ns = 0;
    int64_t events = 0, events_in_session = 0;
    int64_t decisions = 0, quotes_sent = 0, pulls_sent = 0;
    int64_t fills = 0, maker_fills = 0, taker_fills = 0;
    Qty filled_qty = 0, max_abs_inventory = 0, final_inventory = 0;
    int kills = 0, kills_inventory = 0, kills_drawdown = 0, kills_stale = 0;
    int vpin_pull_decisions = 0, vpin_widen_decisions = 0;
    double pnl = 0, spread_capture = 0, adverse_selection = 0, inventory_cost = 0, fees = 0;
    double max_drawdown = 0, gross_traded = 0, drawdown_limit = 0;
    double avg_half_spread_ticks = 0, avg_vpin = 0, avg_sigma_ticks = 0, avg_kappa_ticks = 0;
    double mid_start = 0, mid_end = 0;
    double seconds_quoting = 0;
    int64_t oracle_mismatch_rows = 0;
    FillProbBuckets fill_prob;
    std::vector<Fill> fills_list;
    std::vector<std::pair<Ts, double>> equity;
    double pnl_per_fill() const { return fills ? pnl / (double)fills : 0; }
};

ReplayResult replay(const std::vector<Event>& events, const ReplayConfig& cfg, const std::string& session_name);

// Session exec volume (for the VPIN bucket size) and first/last timestamps.
struct EventStats { Qty exec_volume = 0; Ts first_ts = 0, last_ts = 0; int64_t n = 0; };
EventStats scan_events(const std::vector<Event>& events, Ts start, Ts end);

}  // namespace mm
