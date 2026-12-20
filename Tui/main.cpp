// Terminal market view for the Orderbook: a simulator feeds the book while this draws it.
//
//   OrderbookTUI                      live view (also serves viewers, see --attach)
//   OrderbookTUI --attach             in another window: draw the running host, no second engine
//   OrderbookTUI --snapshot 3         run 3s headless, print one frame (also a quick benchmark)
//   options: --socket PATH (default: a private per-user directory)  --graphs (start on the graphs page)  --stress  --rate N  --seed N
//
// Keys: + / - rate   s stress   p pause   r reset stats   g graphs page   q quit

#include "Remote.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <sys/resource.h>

#include <deque>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <string>

using namespace ftxui;
using namespace tui;
using Clock = std::chrono::steady_clock;

namespace
{

// One line chart on the graphs page: a rolling history plus how to label and scale it.
struct ChartSeries
{
    const char* title;
    std::string (*format)(double);   // Formats a value for the title.
    Color color;
    std::optional<double> lo, hi;    // Fixed axis bounds; unset follows the data.
    bool peak;                       // Downsample by max (keeps spikes) instead of mean.
    std::deque<double> data;
};

// Counters as of the previous sample, so each sample can report the change over its interval.
struct Previous
{
    std::uint64_t ops{ 0 }, trades{ 0 }, volume{ 0 }, buyVolume{ 0 }, rejected{ 0 };
    Histogram latency;
};

// State the UI keeps between frames.
struct UiState
{
    std::vector<ChartSeries> charts;
    Previous prev;
    Clock::time_point lastSample{ Clock::now() };
    bool showGraphs{ false };
    std::vector<double> mids;      // Mid price history for the sparkline.
    std::uint64_t prevOps{ 0 };
    Clock::time_point prevTime{ Clock::now() };
    double opsPerSec{ 0 };
};

std::string Px(double ticks) { return std::format("{:.2f}", ticks / 100.0); } // 10000 ticks = 100.00

std::string Ns(std::uint64_t ns)
{
    if (ns < 1'000) return std::format("{}ns", ns);
    if (ns < 1'000'000) return std::format("{:.1f}us", static_cast<double>(ns) / 1e3);
    if (ns < 1'000'000'000) return std::format("{:.2f}ms", static_cast<double>(ns) / 1e6);
    return std::format("{:.2f}s", static_cast<double>(ns) / 1e9);
}

std::string Spark(const std::vector<double>& values, std::size_t width)
{
    if (values.empty()) return "";
    const std::size_t from = values.size() > width ? values.size() - width : 0;
    const auto [lo, hi] = std::minmax_element(values.begin() + static_cast<long>(from), values.end());
    static const char* blocks[] = { "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    std::string out;
    for (std::size_t i = from; i < values.size(); ++i)
    {
        const double t = *hi > *lo ? (values[i] - *lo) / (*hi - *lo) : 0.5;
        out += blocks[std::min(7, static_cast<int>(t * 8))];
    }
    return out;
}

std::string Bar(double fraction, int width)
{
    std::string out;
    const int n = static_cast<int>(std::clamp(fraction, 0.0, 1.0) * width);
    for (int i = 0; i < n; ++i) out += "█";
    return out;
}

double PeakRssMb()
{
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0); // Bytes on macOS.
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;            // KB on Linux.
#endif
}

Element Row(const std::string& label, const std::string& value, Color valueColor = Color::White)
{
    return hbox({ text(label) | dim | size(WIDTH, EQUAL, 20), text(value) | color(valueColor) });
}

std::string Si(double v)
{
    if (v >= 1e6) return std::format("{:.2f}M", v / 1e6);
    if (v >= 1e3) return std::format("{:.1f}k", v / 1e3);
    return std::format("{:.0f}", v);
}

// The 12 charts, in page order (3 columns x 4 rows). Sample() fills them in the same order.
std::vector<ChartSeries> MakeCharts()
{
    return {
        { "Mid price",           [](double v) { return std::format("{:.2f}", v); },        Color::Cyan,    {},    {},   false, {} },
        { "Spread (ticks)",      [](double v) { return std::format("{:.1f}", v); },        Color::Yellow,  0.0,   {},   false, {} },
        { "Throughput",          [](double v) { return Si(v) + " ops/s"; },               Color::Green,   0.0,   {},   false, {} },
        { "Latency p50",         [](double v) { return Ns(static_cast<std::uint64_t>(v)); }, Color::Green, 0.0,  {},   true,  {} },
        { "Latency p99",         [](double v) { return Ns(static_cast<std::uint64_t>(v)); }, Color::Red,   0.0,  {},   true,  {} },
        { "Imbalance (top 5)",   [](double v) { return std::format("{:+.2f}", v); },       Color::Magenta, -1.0,  1.0,  false, {} },
        { "Volume / s",          [](double v) { return Si(v); },                           Color::Blue,    0.0,   {},   false, {} },
        { "Resting orders",      [](double v) { return Si(v); },                           Color::Cyan,    0.0,   {},   false, {} },
        { "Reject rate",         [](double v) { return std::format("{:.0f}%", v); },       Color::Red,     0.0,   100.0, false, {} },
        { "Buy share of volume", [](double v) { return std::format("{:.0f}%", v); },       Color::Green,   0.0,   100.0, false, {} },
        { "Orders per trade",    [](double v) { return std::format("{:.1f}", v); },        Color::Yellow,  0.0,   {},   false, {} },
        { "Depth (top 10 lvls)", [](double v) { return Si(v); },                           Color::Blue,    0.0,   {},   false, {} },
    };
}

// Appends one point to every chart, at most 10 times a second. Windowed values (throughput,
// latency, reject rate...) are computed from the change since the previous sample.
void Sample(const Snapshot& snap, UiState& ui)
{
    constexpr std::size_t kHistory = 600; // 60 seconds at 10 samples/s.

    const auto now = Clock::now();
    const double dt = std::chrono::duration<double>(now - ui.lastSample).count();
    if (dt < 0.1) return;
    ui.lastSample = now;

    const Stats& s = snap.stats;
    Histogram all;
    std::uint64_t ops = 0, rejected = 0;
    for (int i = 0; i < kOps; ++i)
    {
        all.Add(s.latency[i]);
        ops += s.count[i];
        rejected += s.rejected[i];
    }

    if (ops < ui.prev.ops) // Stats were reset: start the charts over.
    {
        ui.prev = Previous{ };
        for (auto& c : ui.charts) c.data.clear();
    }

    const auto d = [](std::uint64_t now, std::uint64_t before) { return static_cast<double>(now - before); };
    const double dOps = d(ops, ui.prev.ops), dTrades = d(s.trades, ui.prev.trades);
    const double dVolume = d(s.volume, ui.prev.volume), dBuy = d(s.buyVolume, ui.prev.buyVolume);
    const Histogram window = all.Since(ui.prev.latency);

    const auto& bids = snap.book.GetBids();
    const auto& asks = snap.book.GetAsks();
    const bool twoSided = !bids.empty() && !asks.empty();

    double bidTop5 = 0, askTop5 = 0, depth = 0;
    for (std::size_t i = 0; i < std::min<std::size_t>(5, bids.size()); ++i) bidTop5 += bids[i].quantity_;
    for (std::size_t i = 0; i < std::min<std::size_t>(5, asks.size()); ++i) askTop5 += asks[i].quantity_;
    for (std::size_t i = 0; i < std::min<std::size_t>(10, bids.size()); ++i) depth += bids[i].quantity_;
    for (std::size_t i = 0; i < std::min<std::size_t>(10, asks.size()); ++i) depth += asks[i].quantity_;

    // nullopt means "no data this interval": the chart repeats its last value instead of dropping to 0.
    const std::optional<double> values[] = {
        twoSided ? std::optional{ (bids[0].price_ + asks[0].price_) / 200.0 } : std::nullopt,
        twoSided ? std::optional{ static_cast<double>(asks[0].price_ - bids[0].price_) } : std::nullopt,
        dOps / dt,
        window.Total() ? std::optional{ static_cast<double>(window.Percentile(50)) } : std::nullopt,
        window.Total() ? std::optional{ static_cast<double>(window.Percentile(99)) } : std::nullopt,
        bidTop5 + askTop5 > 0 ? std::optional{ (bidTop5 - askTop5) / (bidTop5 + askTop5) } : std::nullopt,
        dVolume / dt,
        static_cast<double>(snap.resting),
        dOps > 0 ? std::optional{ 100.0 * d(rejected, ui.prev.rejected) / dOps } : std::nullopt,
        dVolume > 0 ? std::optional{ 100.0 * dBuy / dVolume } : std::nullopt,
        dTrades > 0 ? std::optional{ dOps / dTrades } : std::nullopt,
        depth,
    };

    for (std::size_t i = 0; i < ui.charts.size(); ++i)
    {
        auto& data = ui.charts[i].data;
        data.push_back(values[i].value_or(data.empty() ? 0.0 : data.back()));
        if (data.size() > kHistory) data.pop_front();
    }

    ui.prev = Previous{ ops, s.trades, s.volume, s.buyVolume, rejected, all };
}

// A line chart (braille graph) with the latest value and range in its title.
Element Chart(const ChartSeries& c)
{
    const std::vector<double> data(c.data.begin(), c.data.end());
    if (data.empty())
        return window(text(std::format(" {} ", c.title)), text("waiting for data...") | dim);

    const auto [mn, mx] = std::minmax_element(data.begin(), data.end());
    const double lo = c.lo.value_or(*mn);
    const double hi = std::max(c.hi.value_or(*mx), lo + 1e-9);
    const bool peak = c.peak;

    // FTXUI asks for `width` columns of heights in [0, height). Each column covers a slice of
    // the history, so the whole window always fits however wide the terminal is.
    auto plot = [data, lo, hi, peak](int width, int height)
    {
        std::vector<int> out(static_cast<std::size_t>(std::max(width, 0)), 0);
        for (int x = 0; x < width; ++x)
        {
            const std::size_t from = static_cast<std::size_t>(x) * data.size() / static_cast<std::size_t>(width);
            const std::size_t to = std::max(from + 1, static_cast<std::size_t>(x + 1) * data.size() / static_cast<std::size_t>(width));
            double v = peak ? data[from] : 0;
            for (std::size_t i = from; i < std::min(to, data.size()); ++i)
                v = peak ? std::max(v, data[i]) : v + data[i];
            if (!peak) v /= static_cast<double>(std::min(to, data.size()) - from);
            out[static_cast<std::size_t>(x)] = std::clamp(static_cast<int>((v - lo) / (hi - lo) * (height - 1)), 0, height - 1);
        }
        return out;
    };

    return window(hbox({ text(std::format(" {} ", c.title)) | bold,
                        text(c.format(data.back())) | color(c.color) | bold,
                        text(std::format("  {} .. {} ", c.format(lo), c.format(hi))) | dim }),
                  graph(plot) | color(c.color) | flex);
}

// Titles differ in length, which would make columns uneven, so the first two columns get an
// equal fixed share of the width and the last takes the rest.
Element GraphPage(const UiState& ui, int width)
{
    Elements rows;
    for (std::size_t r = 0; r < 4; ++r)
    {
        Elements cols;
        for (std::size_t col = 0; col < 3; ++col)
        {
            Element chart = Chart(ui.charts[r * 3 + col]);
            cols.push_back(col < 2 ? chart | size(WIDTH, EQUAL, width / 3) | yflex : chart | flex);
        }
        rows.push_back(hbox(std::move(cols)) | flex);
    }
    return vbox(std::move(rows)) | flex;
}

// Order book ladder: asks above (worst first), spread in the middle, bids below.
Element Ladder(const Snapshot& snap)
{
    constexpr std::size_t kDepth = 12;
    const auto& asks = snap.book.GetAsks();
    const auto& bids = snap.book.GetBids();
    const std::size_t na = std::min(asks.size(), kDepth), nb = std::min(bids.size(), kDepth);

    // Cumulative quantity from the best price outward; the bars are scaled to the biggest one.
    std::vector<Quantity> askCum(na), bidCum(nb);
    Quantity run = 0;
    for (std::size_t i = 0; i < na; ++i) askCum[i] = (run += asks[i].quantity_);
    run = 0;
    for (std::size_t i = 0; i < nb; ++i) bidCum[i] = (run += bids[i].quantity_);
    const double scale = std::max<double>(1, std::max(na ? askCum[na - 1] : 0, nb ? bidCum[nb - 1] : 0));

    Elements rows;
    rows.push_back(text(std::format("{:>9}{:>8}{:>9}", "price", "qty", "total")) | dim);

    for (std::size_t i = kDepth; i-- > 0;) // Asks: pad empty rows so the spread row stays put.
    {
        if (i >= na) { rows.push_back(text("")); continue; }
        rows.push_back(hbox({
            text(std::format("{:>9}{:>8}{:>9} ", Px(asks[i].price_), asks[i].quantity_, askCum[i])),
            text(Bar(askCum[i] / scale, 14)) | color(Color::Red) }));
    }

    if (na && nb)
    {
        const double spread = asks[0].price_ - bids[0].price_;
        rows.push_back(text(std::format("  spread {}   mid {}", Px(spread), Px((asks[0].price_ + bids[0].price_) / 2.0)))
                       | bold | color(spread <= 0 ? Color::Yellow : Color::Cyan));
    }
    else
        rows.push_back(text("  (one-sided book)") | dim);

    for (std::size_t i = 0; i < kDepth; ++i)
    {
        if (i >= nb) { rows.push_back(text("")); continue; }
        rows.push_back(hbox({
            text(std::format("{:>9}{:>8}{:>9} ", Px(bids[i].price_), bids[i].quantity_, bidCum[i])),
            text(Bar(bidCum[i] / scale, 14)) | color(Color::Green) }));
    }

    return window(text(" Depth "), vbox(std::move(rows))) | size(WIDTH, EQUAL, 50);
}

Element Tape(const Snapshot& snap)
{
    Elements rows;
    rows.push_back(text(std::format("{:>9}{:>7}  side", "price", "qty")) | dim);
    for (const Print& p : snap.stats.tape)
        rows.push_back(text(std::format("{:>9}{:>7}  {}", Px(p.price), p.quantity, p.aggressor == Side::Buy ? "BUY" : "SELL"))
                       | color(p.aggressor == Side::Buy ? Color::Green : Color::Red));
    return window(text(" Trades "), vbox(std::move(rows)) | yframe) | size(WIDTH, EQUAL, 30);
}

std::string DescribeEvent(const FlowEvent& e)
{
    const char* side = e.side == Side::Buy ? "B" : "S";
    switch (e.op)
    {
    case Op::Cancel: return std::format("CANCEL #{} {}", e.id, e.outcome == Outcome::Cancelled ? "ok" : "stale");
    case Op::Modify: return std::format("MODIFY #{} {} {}@{}", e.id, side, e.quantity, Px(e.price));
    case Op::Market: return std::format("{:<3} {:<6} #{} {} x{} {}", "MKT", "", e.id, side, e.quantity,
                                        e.outcome == Outcome::Traded ? "filled" : "REJECT");
    default:
        return std::format("ADD {:<3} #{} {} {}@{} {}", OpName(e.op), e.id, side, e.quantity, Px(e.price),
                           e.outcome == Outcome::Rested ? "rest" : e.outcome == Outcome::Traded ? "trade" : "REJECT");
    }
}

Element Events(const Snapshot& snap)
{
    Elements rows;
    for (const FlowEvent& e : snap.stats.events)
    {
        Color c = e.outcome == Outcome::Rejected || e.outcome == Outcome::Stale ? Color::GrayDark
                : e.outcome == Outcome::Traded ? Color::Yellow
                : e.op == Op::Cancel ? Color::Magenta : Color::White;
        rows.push_back(text(DescribeEvent(e)) | color(c));
    }
    return window(text(" Order flow "), vbox(std::move(rows)) | yframe) | flex;
}

Element MarketMetrics(const Snapshot& snap, UiState& ui)
{
    const Stats& s = snap.stats;
    const auto& bids = snap.book.GetBids();
    const auto& asks = snap.book.GetAsks();

    Elements rows;
    if (!bids.empty() && !asks.empty())
    {
        const double bid = bids[0].price_, ask = asks[0].price_;
        // Microprice: mid weighted toward the thinner side, so it leans toward where price will move.
        const double micro = (bid * asks[0].quantity_ + ask * bids[0].quantity_) / (bids[0].quantity_ + asks[0].quantity_);

        Quantity bq = 0, aq = 0;
        for (std::size_t i = 0; i < std::min<std::size_t>(5, bids.size()); ++i) bq += bids[i].quantity_;
        for (std::size_t i = 0; i < std::min<std::size_t>(5, asks.size()); ++i) aq += asks[i].quantity_;
        const double imbalance = static_cast<double>(bq) - aq;

        rows.push_back(Row("best bid / ask", std::format("{} / {}", Px(bid), Px(ask))));
        rows.push_back(Row("spread", std::format("{} ({} ticks)", Px(ask - bid), ask - bid)));
        rows.push_back(Row("mid / microprice", std::format("{} / {:.3f}", Px((bid + ask) / 2), micro / 100.0)));
        rows.push_back(Row("imbalance (top 5)", std::format("{:+.2f}  {}", imbalance / std::max<double>(1, bq + aq), imbalance >= 0 ? "bid heavy" : "ask heavy"),
                           imbalance >= 0 ? Color::Green : Color::Red));
        ui.mids.push_back((bid + ask) / 2);
        if (ui.mids.size() > 240) ui.mids.erase(ui.mids.begin());
    }
    else
        rows.push_back(Row("book", "one-sided", Color::Yellow));

    rows.push_back(Row("resting orders", std::format("{}  ({} bid / {} ask lvls)", snap.resting, bids.size(), asks.size())));
    rows.push_back(separator());

    if (s.hasTrade)
    {
        rows.push_back(Row("last trade", std::format("{} x{}", Px(s.last), s.lastQuantity)));
        rows.push_back(Row("high / low", std::format("{} / {}", Px(s.high), Px(s.low))));
        rows.push_back(Row("VWAP", Px(static_cast<double>(s.notional) / static_cast<double>(s.volume))));
        rows.push_back(Row("volume", std::format("{}  (buy {:.0f}% / sell {:.0f}%)", s.volume,
                           100.0 * static_cast<double>(s.buyVolume) / static_cast<double>(s.volume),
                           100.0 * static_cast<double>(s.sellVolume) / static_cast<double>(s.volume))));
    }

    std::uint64_t adds = 0;
    for (int i = 0; i < kOps; ++i)
        if (i != static_cast<int>(Op::Cancel) && i != static_cast<int>(Op::Modify)) adds += s.count[i];
    const auto cancels = s.count[static_cast<int>(Op::Cancel)], modifies = s.count[static_cast<int>(Op::Modify)];
    const double total = static_cast<double>(adds + cancels + modifies);

    rows.push_back(Row("trades", std::to_string(s.trades)));
    rows.push_back(Row("order:trade ratio", s.trades ? std::format("{:.1f} : 1", total / static_cast<double>(s.trades)) : "-"));
    rows.push_back(Row("flow mix", total ? std::format("add {:.0f}%  cancel {:.0f}%  modify {:.0f}%", 100.0 * adds / total,
                                                       100.0 * cancels / total, 100.0 * modifies / total) : "-"));
    rows.push_back(Row("stale cancels", cancels ? std::format("{:.1f}%", 100.0 * s.rejected[static_cast<int>(Op::Cancel)] / cancels) : "-"));
    rows.push_back(separator());
    rows.push_back(text(" mid  " + Spark(ui.mids, 44)) | color(Color::Cyan));

    return window(text(" Market "), vbox(std::move(rows))) | size(WIDTH, EQUAL, 62);
}

Element Performance(const Snapshot& snap, UiState& ui)
{
    const Stats& s = snap.stats;

    std::uint64_t ops = 0;
    for (auto c : s.count) ops += c;
    const auto now = Clock::now();
    const double dt = std::chrono::duration<double>(now - ui.prevTime).count();
    if (dt > 0.2) // Smooth ops/s across frames.
    {
        const double inst = static_cast<double>(ops - ui.prevOps) / dt;
        ui.opsPerSec = ui.opsPerSec == 0 ? inst : 0.6 * ui.opsPerSec + 0.4 * inst;
        ui.prevOps = ops;
        ui.prevTime = now;
    }

    Elements rows;
    rows.push_back(text(std::format("{:<7}{:>9}{:>9}{:>9}{:>9}{:>9}{:>7}{:>7}", "op", "count", "p50", "p99", "p99.9", "max", "trade%", "rej%")) | dim);
    for (int i = 0; i < kOps; ++i)
    {
        const auto n = s.count[i];
        if (n == 0) continue;
        const Histogram& h = s.latency[i];
        const bool isAdd = i != static_cast<int>(Op::Cancel) && i != static_cast<int>(Op::Modify);
        rows.push_back(text(std::format("{:<7}{:>9}{:>9}{:>9}{:>9}{:>9}{:>7}{:>7}", OpName(static_cast<Op>(i)), n,
                                        Ns(h.Percentile(50)), Ns(h.Percentile(99)), Ns(h.Percentile(99.9)), Ns(h.Max()),
                                        isAdd || i == static_cast<int>(Op::Modify) ? std::format("{:.0f}", 100.0 * s.traded[i] / n) : "-",
                                        std::format("{:.0f}", 100.0 * s.rejected[i] / n))));
    }
    rows.push_back(separator());

    const double uptime = std::chrono::duration<double>(now - s.start).count();
    const std::string mode = snap.paused ? "PAUSED" : snap.stress ? "STRESS (max speed)" : std::format("paced @ {}/s", snap.rate);
    rows.push_back(Row("mode", mode, snap.stress ? Color::Red : snap.paused ? Color::Yellow : Color::Green));
    rows.push_back(Row("throughput", std::format("{:.0f} ops/s now, {:.0f} avg", ui.opsPerSec, uptime > 0 ? static_cast<double>(ops) / uptime : 0.0)));
    rows.push_back(Row("operations", std::to_string(ops)));
    rows.push_back(Row("peak memory", std::format("{:.1f} MB (host process)", snap.peakRssMb)));

    // Integrity checks: a fast engine that is wrong isn't useful.
    const auto& bids = snap.book.GetBids();
    const auto& asks = snap.book.GetAsks();
    const bool crossed = !bids.empty() && !asks.empty() && bids[0].price_ >= asks[0].price_;
    rows.push_back(Row("integrity", crossed ? "CROSSED BOOK" : "ok (book not crossed)", crossed ? Color::Red : Color::Green));
    rows.push_back(text("  latency = AddOrder/Cancel/Modify call incl. lock wait; UI snapshots add to the tail") | dim);

    return window(text(" Performance "), vbox(std::move(rows))) | flex;
}

Element Header(const Snapshot& snap)
{
    return hbox({
        text(" ORDERBOOK ") | bold | inverted,
        text("  simulated market  ") | dim,
        snap.connected ? text("") : text("  HOST DISCONNECTED  ") | bold | color(Color::Red) | inverted,
        filler(),
        text(" +/- rate  s stress  p pause  r reset  g graphs  q quit ") | dim,
    });
}

Element Frame(const Snapshot& snap, UiState& ui, int width)
{
    Sample(snap, ui);

    if (ui.showGraphs)
        return vbox({ Header(snap), GraphPage(ui, width) });

    return vbox({
        Header(snap),
        hbox({ Ladder(snap), Tape(snap), Events(snap) }) | flex,
        hbox({ MarketMetrics(snap, ui), Performance(snap, ui) }),
    });
}

Snapshot Take(Orderbook& book, Shared& shared, const Simulator& sim)
{
    Snapshot snap;
    {
        std::scoped_lock lock{ shared.mutex };
        snap.stats = shared.stats;
    }
    snap.book = book.GetOrderInfos();
    snap.resting = book.Size();
    snap.rate = sim.rate.load();
    snap.stress = sim.stress.load();
    snap.paused = sim.paused.load();
    snap.peakRssMb = PeakRssMb();
    return snap;
}

// Applies a key press to the simulator. Used by the host's own keys and by keys sent from viewers.
void ApplyKey(char key, Simulator& sim, Shared& shared)
{
    switch (key)
    {
    case '+': case '=': sim.rate = std::min(500'000, static_cast<int>(sim.rate.load() * 1.5) + 1); break;
    case '-':           sim.rate = std::max(10, static_cast<int>(sim.rate.load() / 1.5)); break;
    case 's':           sim.stress = !sim.stress; break;
    case 'p':           sim.paused = !sim.paused; break;
    case 'r':           { std::scoped_lock lock{ shared.mutex }; shared.stats = Stats{ }; break; }
    default:            break;
    }
}

// The interactive screen, shared by the host and by viewers: `source` supplies the data to draw
// and `command` handles keys that change the simulation (+ - s p r). q and g are local.
void RunUi(UiState& ui, std::function<Snapshot()> source, std::function<void(char)> command)
{
    auto screen = ScreenInteractive::Fullscreen();

    auto view = Renderer([&] { return Frame(source(), ui, Terminal::Size().dimx); });
    view |= CatchEvent([&](Event e)
    {
        if (!e.is_character()) return false;
        const char key = e.character()[0];
        if (key == 'q') { screen.ExitLoopClosure()(); return true; }
        if (key == 'g') { ui.showGraphs = !ui.showGraphs; return true; }
        if (std::string_view{ "+=-spr" }.find(key) == std::string_view::npos) return false;
        if (key == 'r')
        {
            ui.mids.clear();
            for (auto& c : ui.charts) c.data.clear();
            ui.prev = Previous{ };
        }
        command(key);
        return true;
    });

    // Redraw ~10 times a second even when no key is pressed.
    std::atomic<bool> done{ false };
    std::thread refresh{ [&]
    {
        while (!done)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            screen.PostEvent(Event::Custom);
        }
    } };

    screen.Loop(view);

    done = true;
    refresh.join();
}

// Viewer: draws a host's snapshots; runs no engine of its own.
int RunViewer(const std::string& path, bool graphs)
{
    const int fd = ConnectTo(path);
    if (fd < 0)
    {
        std::cerr << "No host listening on " << path << ".\nStart one first:  OrderbookTUI   (then run this in another window)\n";
        return 1;
    }

    std::mutex mutex;
    Snapshot latest;
    std::thread reader{ [&]
    {
        std::string body;
        Snapshot next;
        while (ReadMessage(fd, body) && Decode(body, next))
        {
            std::scoped_lock lock{ mutex };
            latest = next;
        }
        std::scoped_lock lock{ mutex };
        latest.connected = false; // Host quit (or sent something we can't read).
    } };

    UiState ui;
    ui.charts = MakeCharts();
    ui.showGraphs = graphs;

    RunUi(ui,
          [&] { std::scoped_lock lock{ mutex }; return latest; },
          [&](char key) { SendAll(fd, &key, 1); });

    ::shutdown(fd, SHUT_RDWR); // Wakes the reader so it can be joined.
    reader.join();
    ::close(fd);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    int snapshotSeconds = 0;
    bool graphs = false;
    bool attach = false;
    std::string socketPath;
    bool customSocket = false;
    std::uint64_t seed = std::random_device{}();
    bool stress = false;
    int rate = 2'000;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--stress") stress = true;
        else if (arg == "--graphs") graphs = true;
        else if (arg == "--attach") attach = true;
        else if (arg == "--socket" && hasValue) { socketPath = argv[++i]; customSocket = true; }
        else if (arg == "--snapshot" && hasValue) snapshotSeconds = std::stoi(argv[++i]);
        else if (arg == "--rate" && hasValue) rate = std::stoi(argv[++i]);
        else if (arg == "--seed" && hasValue) seed = std::stoull(argv[++i]);
        else { std::cerr << "usage: OrderbookTUI [--attach] [--socket PATH] [--snapshot SECONDS] [--graphs] [--stress] [--rate N] [--seed N]\n"; return 2; }
    }

    if (!customSocket)
    {
        std::string error;
        socketPath = DefaultSocketPath();
        if (!PrepareSocketDir(socketPath, error)) { std::cerr << "Socket directory problem: " << error << "\n"; return 1; }
    }

    if (attach)
        return RunViewer(socketPath, graphs);

    Orderbook book;
    Shared shared;
    Simulator sim{ book, shared, seed };
    sim.rate = rate;
    sim.stress = stress;

    std::atomic<bool> stop{ false };
    std::thread simThread{ [&] { sim.Run(stop); } };

    UiState ui;
    ui.charts = MakeCharts();
    ui.showGraphs = graphs;

    if (snapshotSeconds > 0)
    {
        // Sample at 10 Hz like the live view does, so the charts have history to draw.
        Snapshot snap;
        for (const auto end = Clock::now() + std::chrono::seconds(snapshotSeconds); Clock::now() < end;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            snap = Take(book, shared, sim);
            Sample(snap, ui);
        }
        ui.prevTime = Clock::now() - std::chrono::seconds(snapshotSeconds);
        auto screen = Screen::Create(Dimension::Fixed(150), Dimension::Fixed(46));
        Render(screen, Frame(snap, ui, 150));
        std::cout << screen.ToString() << "\n";
        stop = true;
        simThread.join();
        return 0;
    }

    // Serve snapshots to any `--attach` viewers, and apply the keys they send back.
    Server server{ socketPath, [&] { return Take(book, shared, sim); }, [&](char key) { ApplyKey(key, sim, shared); } };
    std::string error;
    if (!server.Start(error))
    {
        std::cerr << "Cannot serve on " << socketPath << ": " << error << "\n";
        stop = true;
        simThread.join();
        return 1;
    }
    std::thread serverThread{ [&] { server.Run(stop); } };

    RunUi(ui, [&] { return Take(book, shared, sim); }, [&](char key) { ApplyKey(key, sim, shared); });

    stop = true;
    serverThread.join();
    simThread.join();
    return 0;
}
