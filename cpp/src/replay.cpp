#include "mm/replay.hpp"
#include "mm/verify.hpp"
#include <algorithm>
#include <cmath>

namespace mm {

const std::array<double, FillProbBuckets::N - 1>& FillProbBuckets::edges() {
    static const std::array<double, N - 1> e = {0.0, 0.5, 1, 2, 4, 8, 16, 32, 64, 128};
    return e;
}
int FillProbBuckets::bucket(double ratio) {
    const auto& e = edges();
    if (ratio <= 0) return 0;
    for (int i = 1; i < N - 1; i++) if (ratio <= e[i]) return i;
    return N - 1;
}

EventStats scan_events(const std::vector<Event>& events, Ts start, Ts end) {
    EventStats s;
    for (auto& e : events) {
        if (e.ts < start || e.ts >= end) continue;
        if (s.n == 0) s.first_ts = e.ts;
        s.last_ts = e.ts;
        s.n++;
        if (e.type == EvType::Exec || e.type == EvType::ExecHidden || e.type == EvType::Trade) s.exec_volume += e.qty;
    }
    return s;
}

namespace {

struct OwnOrder {
    bool active = false;
    Side side = Side::Bid;
    Price px = 0;
    Qty qty = 0, remaining = 0;
    Qty qa0 = 0;          // queue ahead at placement
    double qa = 0;        // current estimate (exact for L3, pro-rata for L2)
    Ts placed_ts = 0;
    uint64_t arrival = 0;
    bool got_fill = false;
};

struct Action {
    enum Kind { Quote, Pull, Flatten } kind;
    Ts effect_ts;
    Side side;
    Price px;
    Qty qty;
};

struct Engine {
    const ReplayConfig& cfg;
    const FeedMeta& meta;
    StrategyConfig sc;
    Book book;
    Estimators est;
    ReplayResult res;
    std::deque<Action> pending;
    OwnOrder own[2];
    Price last_target[2] = {0, 0};
    bool target_valid[2] = {false, false};
    Qty inventory = 0;
    double cash = 0, fees_paid = 0;
    double peak_equity = 0, equity = 0;
    Ts killed_until = -1, last_decision_ts = -1, last_ts = -1, last_equity_sample = -1;
    Ts last_fill_ts[2] = {-1, -1};
    std::optional<Price> last_mid2;
    std::deque<Fill> horizon_pending;
    std::map<std::pair<Price, int>, Qty> pending_trades;  // L2: traded qty at (px, side) not yet seen in depth
    double sum_half = 0, sum_vpin = 0, sum_sigma = 0, sum_kappa = 0; int64_t n_dec = 0;
    bool quoting_started = false; Ts quoting_start_ts = 0, quoting_end_ts = 0;
    bool ended = false;
    bool flatten_pending = false;
    std::optional<WindowResync> oracle;
    int64_t oracle_mismatch_rows = 0;

    Engine(const std::vector<Event>&, const ReplayConfig& c) : cfg(c), meta(c.meta), sc(c.strat), book(c.meta.l3), est(c.strat, c.meta) {}

    double to_ccy(Price px_units, Qty qty_units) const {
        return ((double)px_units / meta.price_scale) * ((double)qty_units / meta.qty_scale);
    }
    double fee_for(Price px, Qty qty, bool maker) const {
        double notional = to_ccy(px, qty);
        const Fees& f = sc.fees;
        return notional * (maker ? f.maker_bps : f.taker_bps) / 1e4 + ((double)qty / meta.qty_scale) * (maker ? f.maker_per_unit : f.taker_per_unit);
    }
    bool in_session(Ts ts) const { return ts >= cfg.session_start + cfg.warmup_ns && ts < cfg.session_end; }
    bool killed(Ts ts) const { return ts < killed_until; }

    void record_fill(Ts ts, Side side, Price px, Qty qty, bool maker) {
        double sgn = side == Side::Bid ? 1.0 : -1.0;
        cash -= sgn * to_ccy(px, qty);
        inventory += (Qty)(sgn * (double)qty);
        fees_paid += fee_for(px, qty, maker);
        res.gross_traded += to_ccy(px, qty);
        res.fills++;
        if (maker) res.maker_fills++; else res.taker_fills++;
        res.filled_qty += qty;
        res.max_abs_inventory = std::max(res.max_abs_inventory, std::llabs(inventory));
        Fill f{ts, side, px, qty, last_mid2.value_or(2 * px), maker};
        horizon_pending.push_back(f);
    }

    void close_order(Side s, Ts) {
        OwnOrder& o = own[(int)s];
        if (!o.active) return;
        int b = FillProbBuckets::bucket((double)o.qa0 / (double)sc.quote_qty);
        res.fill_prob.placements[b]++;
        if (o.got_fill) { res.fill_prob.filled[b]++; }
        o.active = false;
    }

    // Fill `take` of our order at its price, mark as filled; closes it when exhausted
    void fill_own(Side s, Qty take, Ts ts, bool maker) {
        OwnOrder& o = own[(int)s];
        take = std::min(take, o.remaining);
        if (take <= 0) return;
        o.remaining -= take;
        last_fill_ts[(int)s] = ts;
        if (!o.got_fill) { o.got_fill = true; int b = FillProbBuckets::bucket((double)o.qa0 / (double)sc.quote_qty); res.fill_prob.time_to_fill_sum[b] += (double)(ts - o.placed_ts) / 1e9; }
        record_fill(ts, s, o.px, take, maker);
        if (o.remaining <= 0) close_order(s, ts);
    }

    void apply_action(const Action& a) {
        Ts ts = a.effect_ts;
        if (a.kind == Action::Pull) { close_order(a.side, ts); return; }
        if (a.kind == Action::Flatten) {
            flatten_pending = false;
            if (inventory == 0) return;
            Side s = inventory > 0 ? Side::Ask : Side::Bid;  // sell if long
            auto px = s == Side::Ask ? book.best_bid() : book.best_ask();
            if (!px) return;
            Qty q = std::llabs(inventory);
            record_fill(ts, s, *px, q, false);
            return;
        }
        // Quote: replace the working order on that side
        close_order(a.side, ts);
        auto bb = book.best_bid(), ba = book.best_ask();
        bool crosses = a.side == Side::Bid ? (ba && a.px >= *ba) : (bb && a.px <= *bb);
        if (crosses) {
            // latency made it marketable: taker fill at the touch (adverse)
            Price px = a.side == Side::Bid ? *ba : *bb;
            record_fill(ts, a.side, px, a.qty, false);
            return;
        }
        OwnOrder& o = own[(int)a.side];
        o = OwnOrder{};
        o.active = true; o.side = a.side; o.px = a.px; o.qty = a.qty; o.remaining = a.qty;
        o.qa0 = book.level_qty(a.side, a.px);
        o.qa = (double)o.qa0;
        o.placed_ts = ts;
        o.arrival = book.next_arrival();  // every order resting now has a smaller arrival index
    }

    static bool worse_than(Price px, Price ours, Side s) { return s == Side::Bid ? px < ours : px > ours; }
    static bool crosses_us(Price px, Price ours, Side ours_side) { return ours_side == Side::Bid ? px <= ours : px >= ours; }

    // Pre-apply fill / queue logic against one market event
    void check_fills(const Event& e) {
        for (int i = 0; i < 2; i++) {
            OwnOrder& o = own[i];
            if (!o.active) continue;
            Side s = o.side;
            switch (e.type) {
            case EvType::Exec: case EvType::ExecHidden: case EvType::Trade: {
                if (e.side != s) break;  // execution against the other side of the book
                if (e.px == o.px) {
                    if (e.type == EvType::Trade) pending_trades[{e.px, (int)s}] += e.qty;
                    double take = std::min((double)e.qty, o.qa);
                    o.qa -= take;
                    Qty rem = e.qty - (Qty)std::llround(take);
                    if (rem > 0) fill_own(s, rem, e.ts, true);
                } else if (worse_than(e.px, o.px, s)) {
                    fill_own(s, e.qty, e.ts, true);  // the aggressor would have hit our better price first
                }
                break;
            }
            case EvType::Add: {
                if (e.side == other(s) && crosses_us(e.px, o.px, s)) fill_own(s, e.qty, e.ts, true);
                break;
            }
            case EvType::SetLevel: {
                Qty before = book.level_qty(e.side, e.px);
                Qty delta = e.qty - before;
                if (e.side == other(s)) {
                    if (delta > 0 && crosses_us(e.px, o.px, s)) fill_own(s, delta, e.ts, true);
                } else if (e.px == o.px && delta < 0) {
                    Qty dec = -delta;
                    Qty& pt = pending_trades[{e.px, (int)s}];
                    Qty trade_part = std::min(dec, pt);
                    pt -= trade_part;
                    Qty cancel_part = dec - trade_part;  // pro-rata: cancels come from anywhere in the queue
                    if (cancel_part > 0 && before > 0) o.qa = std::max(0.0, o.qa - (double)cancel_part * (o.qa / (double)before));
                }
                break;
            }
            case EvType::Reduce: case EvType::Delete: case EvType::Change: {
                const Order* ord = book.find(e.order_id);
                if (ord) {
                    if (ord->side != s || ord->px != o.px || ord->arrival >= o.arrival) break;
                    Qty removed = e.type == EvType::Delete ? ord->qty : e.type == EvType::Reduce ? std::min(e.qty, ord->qty) : std::max<Qty>(0, ord->qty - e.qty);
                    o.qa = std::max(0.0, o.qa - (double)removed);
                } else if (e.type != EvType::Change && e.side == s && e.px == o.px) {
                    o.qa = std::max(0.0, o.qa - (double)e.qty);  // pre-session order (unknown id) was ahead of us
                }
                break;
            }
            default: break;
            }
        }
    }

    void resolve_horizon(Ts now, bool force) {
        while (!horizon_pending.empty() && (force || now >= horizon_pending.front().ts + sc.adverse_horizon_ns)) {
            Fill f = horizon_pending.front();
            horizon_pending.pop_front();
            f.mid_after = last_mid2.value_or(f.mid_at);
            f.mid_after_set = true;
            double sgn = f.side == Side::Bid ? 1.0 : -1.0;
            res.spread_capture += sgn * to_ccy(f.mid_at - 2 * f.px, f.qty) * 0.5;
            res.adverse_selection += sgn * to_ccy(f.mid_after - f.mid_at, f.qty) * 0.5;
            if (cfg.keep_fills) res.fills_list.push_back(f);
        }
    }

    // A decision made on the state at time t reaches the exchange after both delays.
    // Our own fills are still known immediately.
    void send(Action a) { a.effect_ts += cfg.feed_latency_ns + cfg.latency_ns; pending.push_back(a); }

    void kill(Ts ts, int& counter) {
        res.kills++; counter++;
        killed_until = ts + sc.cooldown_ns;
        for (int i = 0; i < 2; i++) { send({Action::Pull, ts, (Side)i, 0, 0}); target_valid[i] = false; }
        send({Action::Flatten, ts, Side::Bid, 0, 0});
        flatten_pending = true;
        peak_equity = equity;  // reset the drawdown reference after the flatten
    }

    void decide(Ts ts) {
        auto bb = book.best_bid(), ba = book.best_ask();
        if (!bb || !ba) return;
        Decision d;
        if (cfg.fixed_bid || cfg.fixed_ask) {
            d.bid = {cfg.fixed_bid.has_value(), cfg.fixed_bid.value_or(0)};
            d.ask = {cfg.fixed_ask.has_value(), cfg.fixed_ask.value_or(0)};
        } else d = mm::decide(sc, meta, est, *bb, *ba, inventory, book.level_qty(Side::Bid, *bb), book.level_qty(Side::Ask, *ba));
        res.decisions++;
        n_dec++; sum_half += d.half_spread_ticks; sum_vpin += est.vpin(); sum_sigma += est.sigma_ticks(); sum_kappa += est.kappa_ticks();
        if (d.pull_all) {
            res.vpin_pull_decisions++;
            for (int i = 0; i < 2; i++) if (target_valid[i]) { send({Action::Pull, ts, (Side)i, 0, 0}); target_valid[i] = false; res.pulls_sent++; }
            return;
        }
        if (est.vpin() > sc.vpin_widen) res.vpin_widen_decisions++;
        Quote qs[2] = {d.bid, d.ask};
        for (int i = 0; i < 2; i++) {
            if (last_fill_ts[i] >= 0 && ts - last_fill_ts[i] < sc.fill_cooldown_ns) qs[i].want = false;
            if (!qs[i].want) {
                if (target_valid[i]) { send({Action::Pull, ts, (Side)i, 0, 0}); target_valid[i] = false; res.pulls_sent++; }
                continue;
            }
            if (target_valid[i] && std::llabs(qs[i].px - last_target[i]) < sc.min_requote_ticks * meta.tick_units) continue;
            send({Action::Quote, ts, (Side)i, qs[i].px, sc.quote_qty});
            last_target[i] = qs[i].px; target_valid[i] = true;
            res.quotes_sent++;
        }
    }

    void end_session(Ts ts) {
        if (ended) return;
        ended = true;
        for (auto& a : pending) if (a.kind != Action::Flatten) apply_action(a);  // let in-flight requests land
        pending.clear();
        for (int i = 0; i < 2; i++) close_order((Side)i, ts);
        resolve_horizon(ts, true);
        quoting_end_ts = ts;
    }

    void run(const std::vector<Event>& events) {
        res.latency_ns = cfg.latency_ns;
        if (cfg.oracle_rows) oracle.emplace(cfg.oracle_levels);
        size_t idx = 0;
        for (const Event& e : events) {
            res.events++;
            idx++;
            bool active_window = in_session(e.ts);
            if (e.ts >= cfg.session_end && !ended) end_session(cfg.session_end);
            if (e.ts >= cfg.session_start && e.ts < cfg.session_end) res.events_in_session++;
            // stale feed: no exchange events for too long while we are quoting
            if (active_window && !ended && last_ts >= 0 && e.ts - last_ts > sc.stale_feed_ns && !killed(e.ts) && quoting_started) kill(last_ts, res.kills_stale);
            // in-flight actions landing before this event
            while (!pending.empty() && pending.front().effect_ts <= e.ts && !ended) { apply_action(pending.front()); pending.pop_front(); }
            if (!ended) check_fills(e);
            auto mid_before = book.mid2();
            bool is_exec = e.type == EvType::Exec || e.type == EvType::ExecHidden || e.type == EvType::Trade;
            if (is_exec && mid_before) est.on_exec(e.ts, e.px, e.qty, e.side, 0.5 * (double)*mid_before);
            book.apply(e);
            if (oracle && idx - 1 < cfg.oracle_rows->size()) {
                const LobsterRow& row = (*cfg.oracle_rows)[idx - 1];
                if (idx == 1) { for (auto& [px, q] : row.asks) book.seed_level(Side::Ask, px, q); for (auto& [px, q] : row.bids) book.seed_level(Side::Bid, px, q); }
                bool strict_ok = true;
                if (!oracle->step(book, row, e, strict_ok, nullptr)) oracle_mismatch_rows++;
            }
            auto mid = book.mid2();
            if (mid) { est.on_mid(e.ts, 0.5 * (double)*mid); last_mid2 = mid; if (res.mid_start == 0 && e.ts >= cfg.session_start) res.mid_start = 0.5 * (double)*mid / meta.price_scale; }
            resolve_horizon(e.ts, false);
            if (active_window && !ended && mid) {
                if (!quoting_started) {
                    quoting_started = true; quoting_start_ts = e.ts; peak_equity = 0;
                    if (sc.max_drawdown <= 0) sc.max_drawdown = 0.02 * to_ccy(*mid, sc.max_inventory) * 0.5;
                }
                equity = cash + to_ccy(*mid, inventory) * 0.5 - fees_paid;
                peak_equity = std::max(peak_equity, equity);
                res.max_drawdown = std::max(res.max_drawdown, peak_equity - equity);
                if (cfg.equity_sample_ns > 0 && e.ts - last_equity_sample >= cfg.equity_sample_ns) { res.equity.emplace_back(e.ts, equity); last_equity_sample = e.ts; }
                if (!killed(e.ts) && !flatten_pending) {
                    if (std::llabs(inventory) > sc.max_inventory) kill(e.ts, res.kills_inventory);
                    else if (peak_equity - equity > sc.max_drawdown) kill(e.ts, res.kills_drawdown);
                    else {
                        bool top_changed = !last_mid2_dec || *last_mid2_dec != *mid;
                        if (top_changed || e.ts - last_decision_ts >= sc.decision_interval_ns) { decide(e.ts); last_decision_ts = e.ts; last_mid2_dec = mid; }
                    }
                }
            }
            last_ts = e.ts;
        }
        if (!ended) end_session(last_ts);
        double mid_end = last_mid2 ? 0.5 * (double)*last_mid2 : 0;
        res.mid_end = mid_end / meta.price_scale;
        res.final_inventory = inventory;
        res.fees = -fees_paid;
        res.pnl = cash + to_ccy((Price)std::llround(mid_end), inventory) - fees_paid;
        res.inventory_cost = res.pnl - res.spread_capture - res.adverse_selection - res.fees;
        if (n_dec) { res.avg_half_spread_ticks = sum_half / n_dec; res.avg_vpin = sum_vpin / n_dec; res.avg_sigma_ticks = sum_sigma / n_dec; res.avg_kappa_ticks = sum_kappa / n_dec; }
        res.seconds_quoting = quoting_started ? (double)(quoting_end_ts - quoting_start_ts) / 1e9 : 0;
        res.oracle_mismatch_rows = oracle_mismatch_rows;
        res.drawdown_limit = sc.max_drawdown;
    }
    std::optional<Price> last_mid2_dec;
};

}  // namespace

ReplayResult replay(const std::vector<Event>& events, const ReplayConfig& cfg, const std::string& session_name) {
    Engine eng(events, cfg);
    Qty bucket = cfg.strat.vpin_bucket_qty;
    if (bucket <= 0) {
        EventStats s = scan_events(events, cfg.session_start, cfg.session_end);
        bucket = std::max<Qty>(1, s.exec_volume / 50);
    }
    eng.est.set_vpin_bucket(bucket);
    eng.run(events);
    eng.res.session = session_name;
    return eng.res;
}

}  // namespace mm
