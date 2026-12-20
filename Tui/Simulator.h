#pragma once

#include "Stats.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace tui
{

// Drives the book with synthetic order flow and times every call.
//
// Model: a mid price does a mean-reverting random walk with occasional volatility bursts.
// Limit orders land near the mid with a geometric offset, so most rest close to the spread and
// some cross it. Quantities are log-normal. The mix is mostly limits, then cancels, modifies,
// and a few market / FillAndKill / FillOrKill / GoodForDay orders.
class Simulator
{
public:
    static constexpr Price kAnchor = 10'000; // Mid starts here and is pulled back toward it.

    Simulator(Orderbook& book, Shared& shared, std::uint64_t seed)
        : book_{ book }, shared_{ shared }, rng_{ seed } { }

    // Controls, safe to change from the UI thread.
    std::atomic<int> rate{ 2'000 };      // Target operations per second when not stressing.
    std::atomic<bool> stress{ false };   // Ignore rate; go as fast as the engine allows.
    std::atomic<bool> paused{ false };

    void Run(const std::atomic<bool>& stop)
    {
        using namespace std::chrono;
        double carry = 0;
        auto last = steady_clock::now();

        while (!stop.load(std::memory_order_relaxed))
        {
            if (paused.load())
            {
                std::this_thread::sleep_for(milliseconds(20));
                last = steady_clock::now();
                continue;
            }

            if (stress.load())
            {
                // Check the flags only every 256 steps so the loop itself stays cheap.
                for (int i = 0; i < 256; ++i)
                    Step();
                last = steady_clock::now();
                carry = 0;
                continue;
            }

            std::this_thread::sleep_for(milliseconds(5));
            const auto now = steady_clock::now();
            carry += rate.load() * duration<double>(now - last).count();
            last = now;
            carry = std::min(carry, rate.load() * 0.1); // Don't burst to catch up after a stall.
            for (; carry >= 1; carry -= 1)
                Step();
        }
    }

private:
    struct Live { OrderId id; Side side; };

    void Step()
    {
        UpdateMid();

        const double r = unit_(rng_);
        if (r < 0.20 && !live_.empty())
            DoCancel();
        else if (r < 0.28 && !live_.empty())
            DoModify();
        else
            DoAdd(PickAddOp());
    }

    void UpdateMid()
    {
        // Occasionally enter a burst of higher volatility.
        if (burstLeft_ == 0 && unit_(rng_) < 0.0005)
            burstLeft_ = 400;
        const double sigma = burstLeft_ > 0 ? 0.40 : 0.05;
        if (burstLeft_ > 0) --burstLeft_;

        mid_ += normal_(rng_) * sigma + 0.001 * (kAnchor - mid_); // Weak pull back to the anchor.
        mid_ = std::max(mid_, 100.0);
    }

    Op PickAddOp()
    {
        static constexpr Op ops[] = { Op::Gtc, Op::Fak, Op::Fok, Op::Gfd, Op::Market };
        return ops[addMix_(rng_)];
    }

    Price LimitPrice(Side side)
    {
        // Mostly passive: placed `offset` ticks behind the mid. A small share is placed through
        // it (marketable), which is what produces trades.
        const int offset = offset_(rng_);
        const Price m = static_cast<Price>(std::lround(mid_));
        const int signed_offset = unit_(rng_) < 0.15 ? -2 : offset + 1;
        return std::max<Price>(side == Side::Buy ? m - signed_offset : m + signed_offset, 1);
    }

    Quantity RandomQuantity()
    {
        const double q = quantity_(rng_); // Already log-normal: median ~20, rare large orders.
        return static_cast<Quantity>(std::clamp(q, 1.0, 1000.0));
    }

    Side RandomSide() { return unit_(rng_) < 0.5 ? Side::Buy : Side::Sell; }

    void DoAdd(Op op)
    {
        const OrderId id = nextId_++;
        const Side side = RandomSide();
        const Quantity qty = RandomQuantity();
        const Price price = op == Op::Market ? 0 : LimitPrice(side);

        OrderPointer order;
        switch (op)
        {
        case Op::Fak:    order = std::make_shared<Order>(OrderType::FillAndKill, id, side, price, qty); break;
        case Op::Fok:    order = std::make_shared<Order>(OrderType::FillOrKill, id, side, price, qty); break;
        case Op::Gfd:    order = std::make_shared<Order>(OrderType::GoodForDay, id, side, price, qty); break;
        case Op::Market: order = std::make_shared<Order>(id, side, qty); break;
        default:         order = std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, qty); break;
        }

        // Size is read outside the timed region: only this thread mutates the book, so
        // "size unchanged and no trades" means the book refused the order.
        const auto before = book_.Size();
        const auto t0 = std::chrono::steady_clock::now();
        const Trades trades = book_.AddOrder(order);
        const auto t1 = std::chrono::steady_clock::now();
        const auto after = book_.Size();

        Outcome outcome = !trades.empty() ? Outcome::Traded
                        : after > before  ? Outcome::Rested
                                          : Outcome::Rejected;

        // Only orders that can still be resting later are candidates for cancel/modify.
        if ((op == Op::Gtc || op == Op::Gfd) && !order->IsFilled())
            Remember({ id, side });

        Record(op, side, price, qty, id, outcome, t1 - t0, trades, side);
    }

    void DoCancel()
    {
        const auto index = std::uniform_int_distribution<std::size_t>(0, live_.size() - 1)(rng_);
        const Live target = live_[index];
        live_[index] = live_.back();
        live_.pop_back();

        const auto before = book_.Size();
        const auto t0 = std::chrono::steady_clock::now();
        book_.CancelOrder(target.id);
        const auto t1 = std::chrono::steady_clock::now();
        const auto after = book_.Size();

        // Size unchanged means the order was already gone (filled or pruned).
        const Outcome outcome = after < before ? Outcome::Cancelled : Outcome::Stale;
        Record(Op::Cancel, target.side, 0, 0, target.id, outcome, t1 - t0, { }, target.side);
    }

    void DoModify()
    {
        const auto index = std::uniform_int_distribution<std::size_t>(0, live_.size() - 1)(rng_);
        const Live target = live_[index];
        const Price price = LimitPrice(target.side);
        const Quantity qty = RandomQuantity();

        const auto t0 = std::chrono::steady_clock::now();
        const Trades trades = book_.ModifyOrder(OrderModify{ target.id, target.side, price, qty });
        const auto t1 = std::chrono::steady_clock::now();

        // shortcut: the book can't say whether the id still existed, so a modify of a
        // filled order shows as Modified. Upgrade by having ModifyOrder report it.
        Record(Op::Modify, target.side, price, qty, target.id,
               trades.empty() ? Outcome::Modified : Outcome::Traded, t1 - t0, trades, target.side);
    }

    void Remember(Live entry)
    {
        constexpr std::size_t kMaxLive = 20'000;
        if (live_.size() < kMaxLive)
            live_.push_back(entry);
        else // Full: overwrite a random slot so memory stays bounded.
            live_[std::uniform_int_distribution<std::size_t>(0, kMaxLive - 1)(rng_)] = entry;
    }

    void Record(Op op, Side side, Price price, Quantity qty, OrderId id, Outcome outcome,
                std::chrono::nanoseconds elapsed, const Trades& trades, Side aggressor)
    {
        std::scoped_lock lock{ shared_.mutex };
        Stats& s = shared_.stats;
        const int i = static_cast<int>(op);

        s.latency[i].Record(static_cast<std::uint64_t>(elapsed.count()));
        ++s.count[i];
        if (!trades.empty()) ++s.traded[i];
        if (outcome == Outcome::Rejected || outcome == Outcome::Stale) ++s.rejected[i];

        for (const Trade& t : trades)
        {
            // The resting order sets the trade price: the ask if a buy crossed, else the bid.
            const Price px = aggressor == Side::Buy ? t.GetAskTrade().price_ : t.GetBidTrade().price_;
            const Quantity q = t.GetBidTrade().quantity_;

            ++s.trades;
            s.volume += q;
            (aggressor == Side::Buy ? s.buyVolume : s.sellVolume) += q;
            s.notional += static_cast<std::uint64_t>(px) * q;
            s.last = px;
            s.lastQuantity = q;
            s.high = s.hasTrade ? std::max(s.high, px) : px;
            s.low = s.hasTrade ? std::min(s.low, px) : px;
            s.hasTrade = true;

            s.tape.push_front({ px, q, aggressor });
            if (s.tape.size() > Stats::kKeep) s.tape.pop_back();
        }

        s.events.push_front({ op, side, price, qty, id, outcome });
        if (s.events.size() > Stats::kKeep) s.events.pop_back();
    }

    Orderbook& book_;
    Shared& shared_;
    std::mt19937_64 rng_;

    double mid_{ kAnchor };
    int burstLeft_{ 0 };
    OrderId nextId_{ 1 };
    std::vector<Live> live_;

    std::uniform_real_distribution<double> unit_{ 0.0, 1.0 };
    std::normal_distribution<double> normal_{ 0.0, 1.0 };
    std::geometric_distribution<int> offset_{ 0.20 };
    std::lognormal_distribution<double> quantity_{ 3.0, 0.8 };
    // GTC, FAK, FOK, GFD, Market.
    std::discrete_distribution<int> addMix_{ 70, 7, 4, 9, 5 };
};

} // namespace tui
