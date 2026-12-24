#include <gtest/gtest.h>
#include "mm/replay.hpp"
using namespace mm;

// Synthetic L3 session: bids 1000 (orders 50,30,20), ask 1002. We quote a fixed bid at 1000 from t=0.
static ReplayConfig base_cfg(Ts latency) {
    ReplayConfig c;
    c.meta = FeedMeta{"synthetic", 1, 1, 1, true};
    c.strat.quote_qty = 10;
    c.strat.fees = Fees{};
    c.strat.vpin_enabled = false;
    c.strat.max_inventory = 1000;
    c.strat.stale_feed_ns = (Ts)1e18;
    c.strat.adverse_horizon_ns = 1;
    c.warmup_ns = 0;
    c.latency_ns = latency;
    c.keep_fills = true;
    return c;
}
static Event ev(Ts ts, EvType t, Side s, Price px, Qty q, uint64_t id) { return Event{ts, 0, t, s, px, q, id}; }

static std::vector<Event> book_setup() {
    return {ev(0, EvType::Add, Side::Bid, 1000, 50, 1), ev(1, EvType::Add, Side::Bid, 1000, 30, 2), ev(2, EvType::Add, Side::Bid, 1000, 20, 3),
            ev(3, EvType::Add, Side::Ask, 1002, 40, 4)};
}

TEST(Queue, ExactQueueAheadFromCancelsAndExecutions) {
    auto evs = book_setup();
    // t=3: first decision (mid valid) -> our bid at 1000 lands at t=3+100. Level has 100 ahead of us.
    evs.push_back(ev(200, EvType::Add, Side::Bid, 1000, 25, 5));     // behind us: no effect
    evs.push_back(ev(300, EvType::Exec, Side::Bid, 1000, 50, 1));    // queue ahead 100 -> 50
    evs.push_back(ev(400, EvType::Delete, Side::Bid, 1000, 30, 2));  // cancel ahead: 50 -> 20
    evs.push_back(ev(500, EvType::Exec, Side::Bid, 1000, 20, 3));    // 20 -> 0, nothing left for us yet
    evs.push_back(ev(600, EvType::Exec, Side::Bid, 1000, 4, 5));     // the next 4 shares trade: they are ours (we were ahead of order 5)
    evs.push_back(ev(700, EvType::Exec, Side::Bid, 1000, 6, 5));     // and the next 6 complete our 10
    evs.push_back(ev(800, EvType::Add, Side::Ask, 1003, 1, 6));
    ReplayConfig c = base_cfg(100);
    c.fixed_bid = 1000;
    ReplayResult r = replay(evs, c, "t");
    ASSERT_EQ(r.fills, 2);
    EXPECT_EQ(r.filled_qty, 10);
    EXPECT_EQ(r.maker_fills, 2);
    EXPECT_EQ(r.fills_list[0].ts, 600);
    EXPECT_EQ(r.fills_list[0].qty, 4);
    EXPECT_EQ(r.fills_list[1].qty, 6);
    EXPECT_EQ(r.final_inventory, 10);
    EXPECT_EQ(r.fill_prob.placements[FillProbBuckets::bucket(100.0 / 10.0)], 1);
    EXPECT_EQ(r.fill_prob.filled[FillProbBuckets::bucket(100.0 / 10.0)], 1);
}

TEST(Queue, ExecutionBeforeOurOrderLandsDoesNotFillUs) {
    auto evs = book_setup();
    evs.push_back(ev(50, EvType::Exec, Side::Bid, 1000, 100, 1));   // whole level trades before our order lands (latency 100)
    evs.push_back(ev(50, EvType::Delete, Side::Bid, 1000, 30, 2));
    evs.push_back(ev(50, EvType::Delete, Side::Bid, 1000, 20, 3));
    evs.push_back(ev(51, EvType::Add, Side::Bid, 999, 10, 7));
    evs.push_back(ev(500, EvType::Exec, Side::Bid, 999, 5, 7));     // execution at a worse price: we were the best bid -> fill
    ReplayConfig c = base_cfg(100);
    c.fixed_bid = 1000;
    ReplayResult r = replay(evs, c, "t");
    ASSERT_EQ(r.fills, 1);
    EXPECT_EQ(r.fills_list[0].ts, 500);
    EXPECT_EQ(r.fills_list[0].qty, 5);
    EXPECT_EQ(r.fills_list[0].px, 1000);
}

TEST(Queue, CrossingOrderFillsUsAndStaleQuoteTakesLiquidity) {
    auto evs = book_setup();
    evs.push_back(ev(200, EvType::Add, Side::Ask, 1000, 3, 8));  // a sell placed at our bid price would have hit us
    ReplayConfig c = base_cfg(100);
    c.fixed_bid = 1000;
    ReplayResult r = replay(evs, c, "t");
    ASSERT_EQ(r.fills, 1);
    EXPECT_EQ(r.fills_list[0].qty, 3);
    EXPECT_TRUE(r.fills_list[0].maker);

    // latency makes the quote marketable: ask dropped to 1000 before our 1001 bid landed -> taker fill at 1000
    auto evs2 = book_setup();
    evs2.push_back(ev(50, EvType::Add, Side::Ask, 1000, 100, 9));
    evs2.push_back(ev(500, EvType::Add, Side::Ask, 1005, 1, 10));
    ReplayConfig c2 = base_cfg(100);
    c2.fixed_bid = 1001;
    ReplayResult r2 = replay(evs2, c2, "t");
    ASSERT_EQ(r2.taker_fills, 1);
    EXPECT_EQ(r2.fills_list[0].px, 1000);
    EXPECT_FALSE(r2.fills_list[0].maker);
}

TEST(Queue, L2ProRataCancelsAndTradeAttribution) {
    ReplayConfig c = base_cfg(100);
    c.meta.l3 = false;
    c.fixed_bid = 1000;
    std::vector<Event> evs = {ev(0, EvType::SetLevel, Side::Bid, 1000, 100, 0), ev(1, EvType::SetLevel, Side::Ask, 1002, 40, 0)};
    // our bid lands at t=101 with 100 ahead. A cancel of 50 (no trade) is pro-rata: 100 -> 50.
    evs.push_back(ev(200, EvType::SetLevel, Side::Bid, 1000, 50, 0));
    // a trade of 50 at our price consumes the queue ahead exactly, then the depth update reflects it (not a cancel)
    evs.push_back(ev(300, EvType::Trade, Side::Bid, 1000, 50, 0));
    evs.push_back(ev(310, EvType::SetLevel, Side::Bid, 1000, 0, 0));
    evs.push_back(ev(320, EvType::SetLevel, Side::Bid, 1000, 30, 0));  // new orders behind us
    evs.push_back(ev(400, EvType::Trade, Side::Bid, 1000, 7, 0));      // next trade is ours
    evs.push_back(ev(500, EvType::SetLevel, Side::Ask, 1003, 1, 0));
    ReplayResult r = replay(evs, c, "t");
    ASSERT_EQ(r.fills, 1);
    EXPECT_EQ(r.fills_list[0].ts, 400);
    EXPECT_EQ(r.fills_list[0].qty, 7);
}

TEST(Queue, AttributionIdentityAndKillSwitch) {
    auto evs = book_setup();
    evs.push_back(ev(200, EvType::Exec, Side::Bid, 1000, 50, 1));   // queue ahead 100 -> 50
    evs.push_back(ev(201, EvType::Exec, Side::Bid, 1000, 30, 2));   // -> 20
    evs.push_back(ev(202, EvType::Exec, Side::Bid, 1000, 20, 3));   // -> 0
    evs.push_back(ev(203, EvType::Add, Side::Bid, 999, 50, 7));
    evs.push_back(ev(250, EvType::Exec, Side::Bid, 999, 10, 7));    // trade at a worse price: ours (10) at 1000
    evs.push_back(ev(300, EvType::Delete, Side::Ask, 1002, 40, 4));
    evs.push_back(ev(301, EvType::Add, Side::Ask, 1010, 5, 11));    // mid jumps to 1004.5: our buy at 1000 gains
    evs.push_back(ev(5000, EvType::Add, Side::Ask, 1010, 5, 12));
    ReplayConfig c = base_cfg(100);
    c.fixed_bid = 1000;
    c.strat.max_inventory = 5;  // 10 filled > 5 -> kill switch flattens at the best bid as a taker
    c.strat.cooldown_ns = 1000;
    ReplayResult r = replay(evs, c, "t");
    EXPECT_EQ(r.kills_inventory, 1);
    EXPECT_EQ(r.taker_fills, 1);
    EXPECT_EQ(r.final_inventory, 0);
    EXPECT_NEAR(r.pnl, r.spread_capture + r.adverse_selection + r.inventory_cost + r.fees, 1e-9);
    EXPECT_EQ(r.maker_fills, 1);
    EXPECT_LT(r.spread_capture, 0);  // the taker flatten crosses the spread: negative capture
}

// Market-data delay and order delay add up: what matters is when the quote lands.
TEST(Queue, FeedLatencyDelaysWhenTheQuoteLands) {
    auto evs = book_setup();
    evs.push_back(ev(80, EvType::Exec, Side::Bid, 1000, 50, 1));
    evs.push_back(ev(200, EvType::Add, Side::Bid, 1000, 25, 5));
    evs.push_back(ev(600, EvType::Exec, Side::Bid, 1000, 30, 2));
    evs.push_back(ev(700, EvType::Exec, Side::Bid, 1000, 20, 3));
    evs.push_back(ev(800, EvType::Exec, Side::Bid, 1000, 10, 5));
    evs.push_back(ev(900, EvType::Add, Side::Ask, 1003, 1, 6));
    auto run = [&](Ts order_ns, Ts feed_ns) {
        ReplayConfig c = base_cfg(order_ns);
        c.feed_latency_ns = feed_ns;
        c.fixed_bid = 1000;
        return replay(evs, c, "t");
    };
    const ReplayResult order_only = run(100, 0), split = run(60, 40), fast = run(60, 0);
    EXPECT_EQ(order_only.fills, split.fills);
    EXPECT_EQ(order_only.filled_qty, split.filled_qty);
    EXPECT_DOUBLE_EQ(order_only.pnl, split.pnl);
    EXPECT_EQ(order_only.fill_prob.placements, split.fill_prob.placements);
    // Landing before the t=80 execution (60) or after it (100) changes the queue joined.
    EXPECT_NE(fast.fill_prob.placements, split.fill_prob.placements);
}
