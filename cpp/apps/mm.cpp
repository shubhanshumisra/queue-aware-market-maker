// mm: CLI for the queue-aware market maker replay.
//   mm verify-lobster  --msg M.csv --book B.csv [--levels 10]
//   mm verify-snapshot --events E.csv --snap0 S0.csv --snap1 S1.csv
//   mm count           (--lobster M.csv | --events E.csv)
//   mm replay          <feed args> --latency-us N [--feed-latency-us M] [--start-sec S --end-sec E] [--json out.json]
//   mm sweep           <feed args> --latencies-us 10,16,... --split-sec 3600 --threads 4 --out results/prefix
// feed args: --lobster M.csv --fees NASDAQ  |  --events E.csv [--l2] --price-scale P --qty-scale Q --tick T --fees VIP0
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "mm/book.hpp"
#include "mm/feeds.hpp"
#include "mm/replay.hpp"
#include "mm/strategy.hpp"
#include "mm/verify.hpp"

using namespace mm;

struct Args {
    std::vector<std::string> pos;
    std::vector<std::pair<std::string, std::string>> kv;
    bool has(const std::string& k) const { for (auto& [a, b] : kv) if (a == k) return true; return false; }
    std::string get(const std::string& k, const std::string& def = "") const { for (auto& [a, b] : kv) if (a == k) return b; return def; }
    double num(const std::string& k, double def) const { return has(k) ? std::stod(get(k)) : def; }
};

Args parse(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; i++) {
        std::string s = argv[i];
        if (s.rfind("--", 0) == 0) {
            std::string k = s.substr(2);
            if (k == "l2" || k == "no-vpin" || k == "keep-fills" || k == "no-kill") { a.kv.emplace_back(k, "1"); continue; }
            if (i + 1 < argc) a.kv.emplace_back(k, argv[++i]);
        } else a.pos.push_back(s);
    }
    return a;
}

struct Feed { std::vector<Event> events; FeedMeta meta; std::string fees; std::vector<LobsterRow> oracle; };

Feed load_feed(const Args& a) {
    Feed f;
    if (a.has("lobster")) {
        f.events = load_lobster_messages(a.get("lobster"));
        f.meta = FeedMeta{a.get("name", "lobster"), 10000, 1, 100, true};
        f.fees = a.get("fees", "NASDAQ");
        if (a.has("book")) f.oracle = load_lobster_orderbook(a.get("book"), (int)a.num("levels", 10));
    } else if (a.has("events")) {
        f.events = load_normalised_events(a.get("events"));
        f.meta = FeedMeta{a.get("name", "csv"), a.num("price-scale", 100), a.num("qty-scale", 1e8), (Price)a.num("tick", 1), !a.has("l2")};
        f.fees = a.get("fees", "VIP0");
    } else throw std::runtime_error("need --lobster or --events");
    return f;
}

StrategyConfig strat_from(const Args& a, const Feed& f) {
    StrategyConfig s;
    s.gamma = a.num("gamma", s.gamma);
    s.tau_sec = a.num("tau", s.tau_sec);
    s.quote_qty = (Qty)a.num("qty", f.meta.l3 && f.meta.qty_scale == 1 ? 100 : 1e6);  // 100 shares | 0.01 BTC
    s.max_inventory = (Qty)a.num("max-inv", 10.0 * (double)s.quote_qty);
    s.max_drawdown = a.num("max-dd", a.has("no-kill") ? 1e18 : 0);
    s.spread_mult = a.num("spread-mult", s.spread_mult);
    s.microprice_weight = a.num("microprice", s.microprice_weight);
    s.fill_cooldown_ns = (Ts)(a.num("fill-cooldown-ms", 500) * 1e6);
    if (a.has("no-kill")) { s.max_inventory = (Qty)1e15; s.stale_feed_ns = (Ts)1e18; }
    s.stale_feed_ns = (Ts)(a.num("stale-sec", (double)s.stale_feed_ns / 1e9) * 1e9);
    s.vpin_enabled = !a.has("no-vpin");
    s.vpin_widen = a.num("vpin-widen", s.vpin_widen);
    s.vpin_pull = a.num("vpin-pull", s.vpin_pull);
    s.adverse_horizon_ns = (Ts)(a.num("horizon-sec", 2.0) * 1e9);
    s.inventory_skew_ticks = a.num("skew-ticks", 0.0);
    s.decision_interval_ns = (Ts)(a.num("decision-ms", 100) * 1e6);
    auto fees = fee_tier(f.fees);
    if (!fees) throw std::runtime_error("unknown fee tier " + f.fees);
    s.fees = *fees;
    return s;
}

std::string csv_header() {
    return "session,latency_us,events,events_in_session,decisions,quotes_sent,pulls_sent,fills,maker_fills,taker_fills,filled_qty,"
           "max_abs_inventory,final_inventory,kills,kills_inventory,kills_drawdown,kills_stale,vpin_pull_decisions,vpin_widen_decisions,"
           "pnl,spread_capture,adverse_selection,inventory_cost,fees,max_drawdown,gross_traded,avg_half_spread_ticks,avg_vpin,avg_sigma_ticks,avg_kappa_ticks,mid_start,mid_end,seconds_quoting";
}
std::string csv_row(const ReplayResult& r) {
    char buf[2048];
    snprintf(buf, sizeof buf,
             "%s,%.3f,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d,%d,%d,%d,%d,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.4f,%.3f,%.4f,%.4f,%.4f,%.4f,%.4f,%.1f",
             r.session.c_str(), (double)r.latency_ns / 1e3, (long long)r.events, (long long)r.events_in_session, (long long)r.decisions,
             (long long)r.quotes_sent, (long long)r.pulls_sent, (long long)r.fills, (long long)r.maker_fills, (long long)r.taker_fills,
             (long long)r.filled_qty, (long long)r.max_abs_inventory, (long long)r.final_inventory, r.kills, r.kills_inventory, r.kills_drawdown,
             r.kills_stale, r.vpin_pull_decisions, r.vpin_widen_decisions, r.pnl, r.spread_capture, r.adverse_selection, r.inventory_cost, r.fees,
             r.max_drawdown, r.gross_traded, r.avg_half_spread_ticks, r.avg_vpin, r.avg_sigma_ticks, r.avg_kappa_ticks, r.mid_start, r.mid_end, r.seconds_quoting);
    return buf;
}

int cmd_verify_lobster(const Args& a) {
    int levels = (int)a.num("levels", 10);
    LobsterVerification v = verify_lobster(a.get("msg"), a.get("book"), levels);
    double n = (double)v.rows;
    printf("{\"rows\":%lld,\"levels\":%d,\"windowed_all_levels_match_rate\":%.6f,\"windowed_l1_match_rate\":%.6f,\"windowed_mismatch_rows\":%lld,"
           "\"first_windowed_mismatch_row\":%lld,\"resyncs\":%lld,\"strict_all_levels_match_rate\":%.6f,\"strict_l1_match_rate\":%.6f,"
           "\"unknown_id_events\":%lld,\"seconds\":%.3f,\"rows_per_sec\":%.0f,\"per_level_windowed_match_rate\":[",
           (long long)v.rows, levels, v.windowed_all_match / n, v.windowed_l1_match / n, (long long)v.windowed_mismatch_rows,
           (long long)v.first_windowed_mismatch, (long long)v.resyncs, v.strict_all_match / n, v.strict_l1_match / n,
           (long long)v.unknown_id_events, v.seconds, n / v.seconds);
    for (int l = 0; l < levels; l++) printf("%s%.6f", l ? "," : "", v.per_level_windowed_rate[l]);
    printf("]}\n");
    return v.windowed_mismatch_rows == 0 ? 0 : 2;
}

int cmd_verify_snapshot(const Args& a) {
    auto events = load_normalised_events(a.get("events"));
    Snapshot s0 = load_snapshot(a.get("snap0")), s1 = load_snapshot(a.get("snap1"));
    bool l3 = !a.has("l2");
    Book book(l3);
    for (auto& e : s0.entries) {
        if (l3) book.seed_order(e.order_id, e.side, e.px, e.qty);
        else book.apply(Event{0, 0, EvType::SetLevel, e.side, e.px, e.qty, 0});
    }
    int64_t applied = 0, skipped = 0, noop = 0;
    for (auto& e : events) {
        if (e.seq <= s0.seq) { skipped++; continue; }
        if (e.seq > s1.seq) break;
        applied++;
        if (!book.apply(e)) noop++;
    }
    // compare: L3 -> every order id (px, qty); L2 -> every level
    int64_t ok = 0, missing = 0, wrong = 0, extra = 0;
    if (l3) {
        std::unordered_map<uint64_t, const SnapshotEntry*> want;
        for (auto& e : s1.entries) want[e.order_id] = &e;
        for (auto& e : s1.entries) {
            const Order* o = book.find(e.order_id);
            if (!o) missing++;
            else if (o->px != e.px || o->qty != e.qty || o->side != e.side) wrong++;
            else ok++;
        }
        extra = (int64_t)book.n_orders() - ok - wrong;
    } else {
        // REST depth snapshots are truncated (Binance: 1000 levels/side), so compare the best `top`
        // levels of the later snapshot and only count our extra levels inside that price range.
        int top = (int)a.num("top", 200);
        std::map<std::pair<int, Price>, Qty> want;
        std::vector<Price> sb, sa;
        for (auto& e : s1.entries) (e.side == Side::Bid ? sb : sa).push_back(e.px);
        std::sort(sb.begin(), sb.end(), std::greater<Price>()); std::sort(sa.begin(), sa.end());
        if ((int)sb.size() > top) sb.resize(top);
        if ((int)sa.size() > top) sa.resize(top);
        for (auto& e : s1.entries) {
            bool in = e.side == Side::Bid ? (!sb.empty() && e.px >= sb.back()) : (!sa.empty() && e.px <= sa.back());
            if (in) want[{(int)e.side, e.px}] = e.qty;
        }
        for (auto& [px, lv] : book.bids()) { if (sb.empty() || px < sb.back()) continue; auto it = want.find({0, px}); if (it == want.end()) extra++; else if (it->second == lv.total) ok++; else wrong++; }
        for (auto& [px, lv] : book.asks()) { if (sa.empty() || px > sa.back()) continue; auto it = want.find({1, px}); if (it == want.end()) extra++; else if (it->second == lv.total) ok++; else wrong++; }
        missing = (int64_t)want.size() - ok - wrong;
        std::vector<SnapshotEntry> kept;
        for (auto& e : s1.entries) if (want.count({(int)e.side, e.px})) kept.push_back(e);
        s1.entries = kept;  // match_rate denominator and best-level check below use the compared set
    }
    // top-of-book agreement too
    auto bb = book.best_bid(), ba = book.best_ask();
    Price sbb = 0, sba = 0;
    for (auto& e : s1.entries) { if (e.side == Side::Bid) sbb = std::max(sbb, e.px); else sba = sba == 0 ? e.px : std::min(sba, e.px); }
    printf("{\"mode\":\"%s\",\"seq0\":%llu,\"seq1\":%llu,\"events_applied\":%lld,\"events_skipped\":%lld,\"noop_events\":%lld,\"snapshot_entries\":%zu,"
           "\"match\":%lld,\"wrong\":%lld,\"missing\":%lld,\"extra\":%lld,\"match_rate\":%.6f,\"best_bid_ok\":%s,\"best_ask_ok\":%s,\"book_orders\":%zu}\n",
           l3 ? "l3" : "l2", (unsigned long long)s0.seq, (unsigned long long)s1.seq, (long long)applied, (long long)skipped, (long long)noop, s1.entries.size(),
           (long long)ok, (long long)wrong, (long long)missing, (long long)extra, (double)ok / (double)s1.entries.size(),
           (bb && *bb == sbb) ? "true" : "false", (ba && *ba == sba) ? "true" : "false", book.n_orders());
    return (wrong + missing + extra) == 0 ? 0 : 2;
}

int cmd_count(const Args& a) {
    Feed f = load_feed(a);
    EventStats s = scan_events(f.events, 0, INT64_MAX);
    int64_t by_type[16] = {0};
    for (auto& e : f.events) by_type[(int)e.type]++;
    double span_sec = (double)(s.last_ts - s.first_ts) / 1e9;
    printf("{\"events\":%lld,\"span_sec\":%.3f,\"events_per_sec\":%.2f,\"events_per_day_extrapolated\":%.0f,\"exec_volume\":%lld,"
           "\"add\":%lld,\"reduce\":%lld,\"delete\":%lld,\"exec\":%lld,\"exec_hidden\":%lld,\"change\":%lld,\"set_level\":%lld,\"trade\":%lld,\"other\":%lld}\n",
           (long long)s.n, span_sec, s.n / span_sec, s.n / span_sec * 86400.0, (long long)s.exec_volume,
           (long long)by_type[0], (long long)by_type[1], (long long)by_type[2], (long long)by_type[3], (long long)by_type[4], (long long)by_type[5],
           (long long)by_type[6], (long long)by_type[7], (long long)by_type[8]);
    return 0;
}

void print_result_json(const ReplayResult& r, FILE* out) {
    fprintf(out, "{\"session\":\"%s\",\"latency_us\":%.3f,\"pnl\":%.4f,\"spread_capture\":%.4f,\"adverse_selection\":%.4f,\"inventory_cost\":%.4f,\"fees\":%.4f,"
                 "\"fills\":%lld,\"maker_fills\":%lld,\"taker_fills\":%lld,\"quotes_sent\":%lld,\"kills\":%d,\"kills_inventory\":%d,\"kills_drawdown\":%d,\"kills_stale\":%d,"
                 "\"max_abs_inventory\":%lld,\"final_inventory\":%lld,\"max_drawdown\":%.4f,\"drawdown_limit\":%.4f,\"avg_half_spread_ticks\":%.3f,\"avg_vpin\":%.4f,\"avg_sigma_ticks\":%.4f,\"avg_kappa_ticks\":%.4f,"
                 "\"vpin_pull_decisions\":%d,\"vpin_widen_decisions\":%d,\"events\":%lld,\"seconds_quoting\":%.1f,\"fill_prob\":[",
            r.session.c_str(), (double)r.latency_ns / 1e3, r.pnl, r.spread_capture, r.adverse_selection, r.inventory_cost, r.fees,
            (long long)r.fills, (long long)r.maker_fills, (long long)r.taker_fills, (long long)r.quotes_sent, r.kills, r.kills_inventory, r.kills_drawdown, r.kills_stale,
            (long long)r.max_abs_inventory, (long long)r.final_inventory, r.max_drawdown, r.drawdown_limit, r.avg_half_spread_ticks, r.avg_vpin, r.avg_sigma_ticks, r.avg_kappa_ticks,
            r.vpin_pull_decisions, r.vpin_widen_decisions, (long long)r.events, r.seconds_quoting);
    for (int b = 0; b < FillProbBuckets::N; b++)
        fprintf(out, "%s{\"bucket\":%d,\"placements\":%lld,\"filled\":%lld}", b ? "," : "", b, (long long)r.fill_prob.placements[b], (long long)r.fill_prob.filled[b]);
    fprintf(out, "]}\n");
}

ReplayConfig make_cfg(const Args& a, const Feed& f, Ts latency_ns, Ts start, Ts end) {
    ReplayConfig c;
    c.meta = f.meta;
    c.strat = strat_from(a, f);
    c.latency_ns = latency_ns;
    c.feed_latency_ns = (Ts)(a.num("feed-latency-us", 0) * 1e3);
    c.session_start = start;
    c.session_end = end;
    c.warmup_ns = (Ts)(a.num("warmup-sec", 60) * 1e9);
    c.keep_fills = a.has("keep-fills");
    if (!f.oracle.empty()) { c.oracle_rows = &f.oracle; c.oracle_levels = (int)a.num("levels", 10); }
    c.equity_sample_ns = (Ts)(a.num("equity-sample-sec", 0) * 1e9);
    return c;
}

int cmd_replay(const Args& a) {
    Feed f = load_feed(a);
    EventStats s = scan_events(f.events, 0, INT64_MAX);
    Ts start = a.has("start-sec") ? (Ts)(a.num("start-sec", 0) * 1e9) : s.first_ts;
    Ts end = a.has("end-sec") ? (Ts)(a.num("end-sec", 0) * 1e9) : s.last_ts + 1;
    ReplayConfig c = make_cfg(a, f, (Ts)(a.num("latency-us", 10) * 1e3), start, end);
    auto t0 = std::chrono::steady_clock::now();
    ReplayResult r = replay(f.events, c, a.get("name", f.meta.name));
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "replayed %lld events in %.2fs (%.0f ev/s)\n", (long long)r.events, secs, r.events / secs);
    print_result_json(r, stdout);
    if (a.has("json")) { FILE* o = fopen(a.get("json").c_str(), "w"); print_result_json(r, o); fclose(o); }
    if (a.has("equity-csv") && !r.equity.empty()) {
        std::ofstream o(a.get("equity-csv"));
        o << "ts_ns,equity\n";
        for (auto& [ts, eq] : r.equity) o << ts << "," << eq << "\n";
    }
    if (a.has("fills-csv")) {
        std::ofstream o(a.get("fills-csv"));
        o << "ts_ns,side,px,qty,mid_at,mid_after,maker\n";
        for (auto& fl : r.fills_list) o << fl.ts << "," << side_name(fl.side) << "," << fl.px << "," << fl.qty << "," << 0.5 * fl.mid_at << "," << 0.5 * fl.mid_after << "," << (fl.maker ? 1 : 0) << "\n";
    }
    return 0;
}

int cmd_sweep(const Args& a) {
    Feed f = load_feed(a);
    std::vector<Ts> lats;
    { std::stringstream ss(a.get("latencies-us", "10,16,26,42,68,110,178,288,465,750,1200,1950,3100,5000")); std::string t; while (std::getline(ss, t, ',')) lats.push_back((Ts)(std::stod(t) * 1e3)); }
    EventStats s = scan_events(f.events, 0, INT64_MAX);
    Ts split = (Ts)(a.num("split-sec", 0) * 1e9);
    Ts lo = a.has("start-sec") ? (Ts)(a.num("start-sec", 0) * 1e9) : s.first_ts;
    Ts hi = a.has("end-sec") ? (Ts)(a.num("end-sec", 0) * 1e9) : s.last_ts + 1;
    std::vector<std::pair<Ts, Ts>> windows;
    if (split <= 0) windows.emplace_back(lo, hi);
    else for (Ts t = lo; t + split / 2 <= hi; t += split) windows.emplace_back(t, std::min(t + split, hi));
    std::string name = a.get("name", f.meta.name);
    struct Job { int w; Ts lat; };
    std::vector<Job> jobs;
    for (int w = 0; w < (int)windows.size(); w++) for (Ts l : lats) jobs.push_back({w, l});
    std::vector<ReplayResult> results(jobs.size());
    std::atomic<size_t> next{0};
    int threads = std::min<int>((int)a.num("threads", 4), 4);
    auto worker = [&] {
        for (size_t j; (j = next.fetch_add(1)) < jobs.size();) {
            auto [w, lat] = jobs[j];
            ReplayConfig c = make_cfg(a, f, lat, windows[w].first, windows[w].second);
            char sn[128];
            double st = (double)windows[w].first / 1e9;
            snprintf(sn, sizeof sn, "%s@%02d:%02d", name.c_str(), (int)(st / 3600) % 24, (int)(st / 60) % 60);
            results[j] = replay(f.events, c, sn);
        }
    };
    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; i++) pool.emplace_back(worker);
    for (auto& t : pool) t.join();
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "%zu replays (%zu windows x %zu latencies) in %.1fs on %d threads\n", jobs.size(), windows.size(), lats.size(), secs, threads);
    std::string prefix = a.get("out", "results/sweep");
    std::ofstream sum(prefix + "_summary.csv"), fp(prefix + "_fillprob.csv");
    sum << csv_header() << "\n";
    fp << "session,latency_us,bucket,ratio_lo,ratio_hi,placements,filled,time_to_fill_sum_sec\n";
    const auto& edges = FillProbBuckets::edges();
    for (auto& r : results) {
        sum << csv_row(r) << "\n";
        for (int b = 0; b < FillProbBuckets::N; b++) {
            double lo_r = b == 0 ? 0 : edges[b - 1], hi_r = b == 0 ? 0 : (b < FillProbBuckets::N - 1 ? edges[b] : 1e9);
            fp << r.session << "," << (double)r.latency_ns / 1e3 << "," << b << "," << lo_r << "," << hi_r << "," << r.fill_prob.placements[b] << "," << r.fill_prob.filled[b] << "," << r.fill_prob.time_to_fill_sum[b] << "\n";
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    try {
        Args a = parse(argc, argv);
        if (a.pos.empty()) { fprintf(stderr, "usage: mm <verify-lobster|verify-snapshot|count|replay|sweep> [args]\n"); return 1; }
        const std::string& cmd = a.pos[0];
        if (cmd == "verify-lobster") return cmd_verify_lobster(a);
        if (cmd == "verify-snapshot") return cmd_verify_snapshot(a);
        if (cmd == "count") return cmd_count(a);
        if (cmd == "replay") return cmd_replay(a);
        if (cmd == "sweep") return cmd_sweep(a);
        fprintf(stderr, "unknown command %s\n", cmd.c_str());
        return 1;
    } catch (const std::exception& ex) {
        fprintf(stderr, "error: %s\n", ex.what());
        return 1;
    }
}
