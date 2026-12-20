#pragma once

#include "Orderbook.h"

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>

// Shared state between the simulator thread (writer) and the UI thread (reader).
namespace tui
{

// Every operation we time and count. Adds are split by order type because their costs differ.
enum class Op : int { Gtc, Fak, Fok, Gfd, Market, Cancel, Modify, Count };
constexpr int kOps = static_cast<int>(Op::Count);

inline const char* OpName(Op op)
{
    constexpr const char* names[] = { "GTC", "FAK", "FOK", "GFD", "MKT", "CANCEL", "MODIFY" };
    const int i = static_cast<int>(op);
    return i >= 0 && i < kOps ? names[i] : "?"; // Bounds-checked: the value can come from a socket.
}

// Log-linear latency histogram (like HdrHistogram, ~12% bucket resolution): 8 sub-buckets per
// power of two. Recording is O(1) with no allocation; percentiles walk 512 buckets, no sorting.
class Histogram
{
public:
    void Record(std::uint64_t ns)
    {
        ++counts_[Index(ns)];
        ++total_;
        if (ns > max_) max_ = ns;
    }

    // Merge another histogram into this one.
    void Add(const Histogram& other)
    {
        for (int i = 0; i < kBuckets; ++i) counts_[i] += other.counts_[i];
        total_ += other.total_;
        if (other.max_ > max_) max_ = other.max_;
    }

    // Samples recorded since `earlier`, an older copy of this same histogram. Lets the UI show
    // latency for the last interval instead of the whole run. Max is not windowed.
    Histogram Since(const Histogram& earlier) const
    {
        Histogram d = *this;
        for (int i = 0; i < kBuckets; ++i) d.counts_[i] -= earlier.counts_[i];
        d.total_ -= earlier.total_;
        return d;
    }

    std::uint64_t Total() const { return total_; }
    std::uint64_t Max() const { return max_; }

    // Lower bound of the bucket holding the p-th percentile (p in 0..100).
    std::uint64_t Percentile(double p) const
    {
        if (total_ == 0) return 0;
        const auto target = static_cast<std::uint64_t>(std::ceil(p / 100.0 * static_cast<double>(total_)));
        std::uint64_t seen = 0;
        for (int i = 0; i < kBuckets; ++i)
        {
            seen += counts_[i];
            if (seen >= target && seen > 0) return LowerBound(i);
        }
        return max_;
    }

private:
    static constexpr int kSub = 8;
    static constexpr int kBuckets = 64 * kSub;

    static int Index(std::uint64_t v)
    {
        if (v < kSub) return static_cast<int>(v);
        const int msb = 63 - std::countl_zero(v);
        return (msb - 2) * kSub + static_cast<int>((v >> (msb - 3)) & (kSub - 1));
    }

    static std::uint64_t LowerBound(int idx)
    {
        if (idx < kSub) return static_cast<std::uint64_t>(idx);
        const int msb = idx / kSub + 2;
        return static_cast<std::uint64_t>(kSub + idx % kSub) << (msb - 3);
    }

    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_{ 0 };
    std::uint64_t max_{ 0 };
};

enum class Outcome { Rested, Traded, Rejected, Cancelled, Stale, Modified };

// One line of the event log.
struct FlowEvent
{
    Op op;
    Side side;
    Price price;
    Quantity quantity;
    OrderId id;
    Outcome outcome;
};

// One line of the trade tape. Side is the aggressor (the order that crossed the book).
struct Print
{
    Price price;
    Quantity quantity;
    Side aggressor;
};

struct Stats
{
    std::array<Histogram, kOps> latency;
    std::array<std::uint64_t, kOps> count{};    // Calls made.
    std::array<std::uint64_t, kOps> traded{};   // Adds that produced a trade.
    std::array<std::uint64_t, kOps> rejected{}; // Adds refused by the book; cancels of ids that were already gone.

    std::uint64_t trades{ 0 };
    std::uint64_t volume{ 0 };
    std::uint64_t buyVolume{ 0 };  // Volume where a buy was the aggressor.
    std::uint64_t sellVolume{ 0 };
    std::uint64_t notional{ 0 };   // sum(price * qty), for VWAP.
    bool hasTrade{ false };
    Price last{ 0 }, high{ 0 }, low{ 0 };
    Quantity lastQuantity{ 0 };

    std::deque<Print> tape;
    std::deque<FlowEvent> events;

    std::chrono::steady_clock::time_point start{ std::chrono::steady_clock::now() };

    static constexpr std::size_t kKeep = 40; // Rows kept in tape and event log.
};

// The mutex guards every field of stats.
struct Shared
{
    std::mutex mutex;
    Stats stats;
};

} // namespace tui
