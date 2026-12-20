# Orderbook: High-Performance C++ Order Matching Engine

A sophisticated, production-grade order matching engine implemented in modern C++ (C++26). This project provides a complete implementation of an electronic order book system commonly used in financial trading platforms, exchanges, and market microstructure applications.

<p align="center">
  <img src="docs/media/demo.gif" alt="30-second demo of the terminal market view: dashboard, then the 12-chart graphs page, then a stress burst" width="900">
</p>

<p align="center"><sub>The terminal market view (<a href="docs/media/demo.mp4">watch the 30-second demo as MP4</a>): a simulated market driving the engine, with live book depth, trades, latency percentiles and 12 rolling charts.</sub></p>

## 📋 Table of Contents

- [Overview](#overview)
- [Terminal Market View](#terminal-market-view)
- [Project Structure](#project-structure)
- [Core Components](#core-components)
- [Order Types](#order-types)
- [Order Sides](#order-sides)
- [Type Definitions](#type-definitions)
- [API Reference](#api-reference)
- [Code Examples](#code-examples)
- [Building the Project](#building-the-project)
- [Testing](#testing)
- [Architecture and Design](#architecture-and-design)
- [Thread Safety](#thread-safety)
- [Performance Considerations](#performance-considerations)

---

## Overview

The Orderbook project is a comprehensive order matching system that handles:

- **Order Management**: Add, cancel, and modify orders with full lifecycle tracking
- **Price-Time Priority**: Implements standard market rules for order matching
- **Multiple Order Types**: Supports GoodTillCancel, FillAndKill, FillOrKill, GoodForDay, and Market orders
- **Automatic Matching**: Real-time order matching with detailed trade information
- **Thread-Safe Operations**: Built-in thread safety with mutex protection and background pruning threads
- **Order Book Snapshot**: Retrieve current bid/ask levels with quantities and order counts
- **Live Terminal Market View**: A simulated market, depth ladder, trade tape, latency percentiles and 12 live charts, viewable from one or several terminal windows

### Key Features

Fast order matching algorithm<br>
Support for complex order types<br>
Automatic order pruning for GoodForDay orders<br>
Thread-safe concurrent operations<br>
Detailed trade information and reporting<br>
Clean, extensible C++26 design<br>
Live terminal dashboard with latency and throughput metrics<br>

---

## Terminal Market View

`OrderbookTUI` runs a simulated market against the engine and draws it live in the terminal, like a trading screen with an engine-performance panel attached. It exists to make the engine observable: you can watch the book move, and see what each operation costs while it happens.

| Dashboard | Graphs |
| --- | --- |
| ![Dashboard](docs/media/dashboard.png) | ![Graphs](docs/media/graphs.png) |

Under stress (`s`) the simulator drops its pacing and drives the engine as fast as it can:

| Dashboard under stress | Graphs under stress |
| --- | --- |
| ![Dashboard under stress](docs/media/dashboard-stress.png) | ![Graphs under stress](docs/media/graphs-stress.png) |

### Running it

```bash
cmake -S . -B build && cmake --build build   # first configure downloads FTXUI and googletest
./build/OrderbookTUI                         # live view
./build/OrderbookTUI --snapshot 3            # run 3 seconds headless and print one frame
```

Requires macOS or Linux (it uses POSIX sockets). Options:

| Option | Meaning |
| --- | --- |
| `--rate N` | Target operations per second when paced (default 2000) |
| `--stress` | Start in stress mode (no pacing) |
| `--graphs` | Start on the graphs page |
| `--seed N` | Fix the random seed so a run is repeatable |
| `--snapshot SECONDS` | Run headless for N seconds, print one frame, exit (also a quick benchmark) |
| `--attach` | Viewer mode, see [Two windows](#two-windows-one-engine) |
| `--socket PATH` | Socket for host and viewers (default: a private per-user directory) |

Keys: `+` / `-` change the rate, `s` toggles stress, `p` pauses, `r` resets the statistics and charts, `g` switches between the dashboard and the graphs page, `q` quits.

### Two windows, one engine

The host process (plain `OrderbookTUI`) also serves its state over a Unix socket. In another terminal window, run:

```bash
./build/OrderbookTUI --attach --graphs
```

The viewer runs no engine and no simulator; it only draws what the host sends about ten times a second, and forwards `+ - s p r` back to the host, so either window can control the run. Several viewers can attach at once (for example one on the dashboard and one on the graphs). Each viewer builds its own chart history from the moment it attaches.

The socket lives in a directory only your user can enter, and both ends verify that the process on the other side runs as the same user. Host and viewer must be the same build on the same machine, because the wire format is a raw memory dump rather than a portable protocol.

### The simulator

There is no real market feed, so a simulator produces the order flow:

- The **mid price** follows a random walk that is gently pulled back toward 100.00 and occasionally enters a burst of higher volatility.
- Most limit orders are placed several ticks behind the mid (so the book builds up near the spread). About 15% are placed through the mid, which is what produces trades.
- Order sizes are log-normal: a median of about 20 and an occasional large order, capped at 1,000.
- About 20% of operations are cancels and 8% are modifies, aimed at orders the simulator placed earlier. The rest are new orders, in the ratio 70 : 9 : 7 : 4 : 5 for GoodTillCancel : GoodForDay : FillAndKill : FillOrKill : Market.
- **Paced** mode targets a fixed operations-per-second rate. **Stress** mode ignores the rate and runs flat out.

Prices are shown in dollars; internally they are integer ticks of 0.01.

### The dashboard

**Depth.** The order book as a ladder. Asks (sell orders) are red above the spread, bids (buy orders) are green below it. For each price level: the price, the quantity resting there, and the *total* quantity from the best price outward. The bars show that cumulative total, so a steep bar means thick liquidity close to the spread. The row in the middle shows the current spread and mid price.

**Trades.** The most recent trades, newest first. The price is the price of the resting order that was hit. The side is the *aggressor*, the order that crossed the book: `BUY` means a buyer lifted an offer, `SELL` means a seller hit a bid.

**Order flow.** Every operation the engine receives, newest first, with its outcome:

| Line | Meaning |
| --- | --- |
| `ADD GTC … rest` | The order was added and is now resting on the book |
| `ADD GTC … trade` | The order matched against resting orders (it may still have a remainder resting) |
| `ADD FAK … REJECT` | The book refused it: a FillAndKill with nothing to cross, a FillOrKill that could not be filled in full, or a Market order with an empty opposite side |
| `CANCEL #n ok` | The order was removed |
| `CANCEL #n stale` | The order was already gone (filled) by the time the cancel arrived |
| `MODIFY` | The order was replaced (cancel plus re-add, so it loses its place in the queue) |

**Market panel.**

| Metric | What it shows |
| --- | --- |
| best bid / ask | The highest price a buyer will pay and the lowest a seller will accept |
| spread | Ask minus bid, in price and in ticks. One tick is the tightest possible |
| mid / microprice | Mid is the average of best bid and ask. Microprice weights each side by the *opposite* side's size, `(bid × askQty + ask × bidQty) / (bidQty + askQty)`, so it leans toward the thinner side, which is usually where the price moves next |
| imbalance (top 5) | `(bidQty − askQty) / (bidQty + askQty)` over the best five levels of each side. +1 means only bids, −1 only asks. Positive ("bid heavy") means more buying interest near the top |
| resting orders | Orders currently on the book, and how many price levels each side has |
| last trade | Price and size of the most recent trade |
| high / low | Highest and lowest trade price since the start (or the last reset) |
| VWAP | Volume-weighted average price: total traded value divided by total traded quantity |
| volume | Total quantity traded, split by which side was the aggressor |
| trades | Number of matches that happened |
| order:trade ratio | Operations (adds, cancels, modifies) per trade. High means most of the flow is passive quoting; low means most orders cross |
| flow mix | The share of adds, cancels and modifies |
| stale cancels | Share of cancels that arrived after the order had already been filled |
| mid (sparkline) | The mid price over the recent past |

**Performance panel.** One row per operation type (GTC, FAK, FOK, GFD, MKT, CANCEL, MODIFY):

| Column | What it shows |
| --- | --- |
| count | Calls made |
| p50 | Median latency of one call: half of all calls were faster than this |
| p99 | 99% of calls were faster than this: the "bad but not rare" case |
| p99.9 | The slow tail: 1 call in 1,000 is at least this slow |
| max | The single slowest call. Exact, not bucketed |
| trade% | Share of those calls that produced at least one trade |
| rej% | Share the book refused (for CANCEL: the order was already gone) |

Below the table: **mode** (paced rate, stress, or paused), **throughput** (operations per second, right now and averaged since the start), **operations** (total so far), **peak memory** (of the host process), and **integrity**, a continuous check that the book is never crossed (best bid must stay below best ask; if it ever fails, the line turns red and says `CROSSED BOOK`).

### The graphs

The graphs page shows 12 charts, each covering the last 60 seconds, with one point every 100 ms. The title of each chart gives the current value and the range of the vertical axis. Throughput, latency, reject rate and similar charts start at zero; mid price and spread follow the data; imbalance is fixed at −1 to +1; percentages are 0–100.

| Chart | What it shows | How to read it |
| --- | --- | --- |
| **Mid price** | The average of best bid and ask, in dollars | The price path of the simulated market. The axis auto-scales, so small moves look large: read the range in the title |
| **Spread (ticks)** | Ask minus bid, in ticks of 0.01 | 1 is a tight market. Spikes mean the book briefly thinned out at the top |
| **Throughput** | Operations the engine completed per second (adds, cancels and modifies together) | Flat at the target rate when paced. In stress mode it shows the ceiling the engine can sustain |
| **Latency p50** | Median time of one engine call during the last 100 ms | The typical cost of an operation. It reflects *recent* behaviour, not the whole run |
| **Latency p99** | The 99th-percentile call time during the last 100 ms | The tail. Spikes here are slow outliers, for example a market order sweeping many levels, a FillOrKill scanning the book, or the engine lock being held by the UI's own snapshot |
| **Imbalance (top 5)** | Bid size minus ask size, as a fraction of their sum, over the best five levels | Above zero: more buyers waiting near the top. Below zero: more sellers |
| **Volume / s** | Quantity traded per second | How active the market is. Bursts line up with volatility bursts and stress mode |
| **Resting orders** | Orders on the book right now | Climbs when adds outpace cancels and fills, which is what stress mode does |
| **Reject rate** | Share of operations in the last interval that the book refused | Mostly FillAndKill/FillOrKill orders that could not execute, plus stale cancels. Roughly stable for a given order mix |
| **Buy share of volume** | Share of traded quantity where the buyer was the aggressor | Around 50% is balanced; sustained values above it mean buyers are driving the price up |
| **Orders per trade** | Operations per trade in the last interval | Low: much of the flow crosses the spread. High: mostly passive quotes and cancels |
| **Depth (top 10 lvls)** | Total quantity within the ten best levels on both sides | How much liquidity is available near the price. Grows when the book fills up |

The latency charts are computed from the *change* in the latency histograms over each interval. That is why they react to a stall within a second, where the table's whole-run percentiles would barely move.

### Measured performance

Measured on the author's MacBook Air with a Release build; treat these as indicative, not as a benchmark suite.

- **Paced at about 4,500 ops/s:** median add around 0.8 µs, p99 around 11 µs.
- **Stress mode:** roughly 1.3 million operations per second sustained over 5 seconds, peaking above 2 million, while the book grows to about a million resting orders. Median call times stay under a microsecond for most operation types.
- **FillOrKill is the slowest operation.** Its fill check walks every price level, so its tail is much longer than the others.

### Limitations to know about

- Latency is measured around the engine call and **includes time spent waiting for the engine lock**. The UI's own book snapshot (`GetOrderInfos`) takes that lock and walks every resting order, so with hundreds of thousands of resting orders it adds stalls to the latency tail and the max column. The footer of the performance panel notes this.
- The simulator cannot tell whether a modify hit an order that was already filled, so such a modify is shown as a plain `MODIFY`.
- Percentiles come from a log-linear histogram with about 12% bucket width, so p50/p99/p99.9 are accurate to roughly that much; `max` is exact.
- A viewer's charts start empty when it attaches.

---

## Project Structure

```
orderbook/
├── main.cpp                          # Minimal engine entry point
├── Orderbook.h                       # Core orderbook interface
├── Orderbook.cpp                     # Orderbook implementation
├── Order.h                           # Order class definition
├── OrderType.h                       # Order type enumeration
├── Side.h                            # Buy/Sell side enumeration
├── OrderModify.h                     # Order modification class
├── Trade.h                           # Trade result class
├── TradeInfo.h                       # Trade information structure
├── LevelInfo.h                       # Price level information
├── OrderbookLevelInfos.h             # Bid/Ask level aggregation
├── Constants.h                       # Global constants
├── Usings.h                          # Type aliases
├── CMakeLists.txt                    # Build: Orderbook, OrderbookTest, OrderbookTUI
├── Tui/                              # Terminal market view
│   ├── main.cpp                      # Dashboard, graphs page, host and viewer modes
│   ├── Simulator.h                   # Synthetic order flow and per-call timing
│   ├── Stats.h                       # Latency histogram and shared statistics
│   └── Remote.h                      # Snapshot wire format and Unix-socket server
├── docs/media/                       # Screenshots, demo GIF and MP4 used in this README
└── OrderbookTest/                    # Test suite
    ├── test.cpp                      # Google Test test cases
    ├── pch.h/pch.cpp                 # Precompiled headers
    └── TestFiles/                    # Scenario files (one per test)
        ├── Cancel_Success.txt
        ├── Match_FillAndKill.txt
        ├── Match_FillAndKill_Remainder.txt
        ├── Match_FillOrKill_Hit.txt
        ├── Match_FillOrKill_Miss.txt
        ├── Match_GoodTillCancel.txt
        ├── Match_Market.txt
        └── Modify_Side.txt
```

---

## Core Components

### 1. **Orderbook** (Orderbook.h / Orderbook.cpp)

The main order book engine responsible for managing all orders, performing matches, and maintaining order state.

#### Key Data Structures:

```cpp
// Bid orders: highest price first (descending order)
std::map<Price, OrderPointers, std::greater<Price>> bids_;

// Ask orders: lowest price first (ascending order)
std::map<Price, OrderPointers, std::less<Price>> asks_;

// Order lookup table for O(1) access by order ID
std::unordered_map<OrderId, OrderEntry> orders_;

// Level data tracking: quantity and order count at each price
std::unordered_map<Price, LevelData> data_;
```

#### Public Methods:

- `Trades AddOrder(OrderPointer order)` - Add a new order to the book
- `void CancelOrder(OrderId orderId)` - Cancel an existing order
- `Trades ModifyOrder(OrderModify order)` - Modify an existing order
- `std::size_t Size() const` - Get total number of orders
- `OrderbookLevelInfos GetOrderInfos() const` - Get current bid/ask levels

#### Internal Features:

- **Automatic Pruning**: Background thread that prunes GoodForDay orders at 16:00 local time daily
- **Thread-Safe Access**: All operations protected by mutex
- **Order Matching**: Implements price-time priority matching algorithm
- **Level Data Tracking**: Maintains quantity and count at each price level

---

### 2. **Order** (Order.h)

Represents a single order in the system.

#### Properties:

```cpp
class Order {
    OrderType orderType_;        // Type of order (GTC, FAK, FOK, GFD, Market)
    OrderId orderId_;            // Unique identifier
    Side side_;                  // Buy or Sell
    Price price_;                // Order price (NaN for Market orders)
    Quantity initialQuantity_;   // Original quantity requested
    Quantity remainingQuantity_; // Amount not yet filled
};
```

#### Key Methods:

- `GetOrderId()` - Get unique order identifier
- `GetSide()` - Get Buy or Sell side
- `GetPrice()` - Get order price
- `GetOrderType()` - Get order type
- `GetInitialQuantity()` - Get original quantity
- `GetRemainingQuantity()` - Get unfilled quantity
- `GetFilledQuantity()` - Get filled quantity (calculated)
- `IsFilled()` - Check if completely filled
- `Fill(Quantity)` - Mark quantity as filled
- `ToGoodTillCancel(Price)` - Convert market order to limit order

#### Constructors:

```cpp
// Limit order with explicit price
Order(OrderType type, OrderId id, Side side, Price price, Quantity qty);

// Market order (convenience constructor)
Order(OrderId id, Side side, Quantity qty);
```

---

### 3. **Trade & TradeInfo** (Trade.h / TradeInfo.h)

Represents the result of a trade between two orders.

```cpp
struct TradeInfo {
    OrderId orderId_;    // Order that participated in trade
    Price price_;        // Trade execution price
    Quantity quantity_;  // Quantity traded
};

class Trade {
    TradeInfo bidTrade_;  // Information about the bid side
    TradeInfo askTrade_;  // Information about the ask side
};
```

#### Usage:

```cpp
const auto& bidInfo = trade.GetBidTrade();
const auto& askInfo = trade.GetAskTrade();

std::cout << "Bid Order " << bidInfo.orderId_
          << " traded " << bidInfo.quantity_
          << " @ " << bidInfo.price_ << std::endl;
```

---

## Order Types

The orderbook supports five distinct order types, each with unique behavior:

### 1. **GoodTillCancel (GTC)**

Orders remain in the book until explicitly cancelled or filled.

**Characteristics:**

- Persists across multiple trading sessions
- No automatic expiration
- Most common in traditional exchanges

**Example:**

```cpp
// Create a GTC order to buy 100 shares at price 50
auto order = std::make_shared<Order>(
    OrderType::GoodTillCancel,
    12345,              // Order ID
    Side::Buy,
    50,                 // Price
    100                 // Quantity
);

auto trades = orderbook.AddOrder(order);
// Order remains in book until cancelled or filled
```

---

### 2. **FillAndKill (FAK)**

Orders are immediately cancelled if they cannot be fully filled.

**Characteristics:**

- Attempts to match as much as possible
- Any remaining quantity is cancelled
- Useful for traders who want to guarantee execution
- No remaining orders left in the book

**Example:**

```cpp
// Buy 50 shares at price 45 - will only execute if 50+ shares available
auto order = std::make_shared<Order>(
    OrderType::FillAndKill,
    12346,
    Side::Buy,
    45,    // Price
    50     // Quantity
);

auto trades = orderbook.AddOrder(order);
// If only 30 shares were available:
//   - 30 shares would be filled
//   - Remaining 20 shares would be cancelled
//   - No order remains in the book
```

---

### 3. **FillOrKill (FOK)**

Orders are completely filled or completely cancelled.

**Characteristics:**

- All-or-nothing execution
- Stricter than FillAndKill
- No partial fills accepted
- Useful for institutional traders

**Example:**

```cpp
// Must buy exactly 100 shares at price 52, otherwise reject entirely
auto order = std::make_shared<Order>(
    OrderType::FillOrKill,
    12347,
    Side::Buy,
    52,    // Price
    100    // Quantity
);

auto trades = orderbook.AddOrder(order);
// If fewer than 100 shares available at price 52 or better:
//   - Entire order is cancelled
//   - No trades occur
// If 100+ shares available:
//   - Order is completely filled
//   - No order remains in the book
```

---

### 4. **GoodForDay (GFD)**

Orders automatically expire at end of trading day (16:00 local time).

**Characteristics:**

- Implicit expiration at market close
- Background thread automatically prunes expired orders
- Daily reset - order doesn't carry to next trading day
- Common in equity markets

**Example:**

```cpp
// Sell 200 shares at price 75 - expires at 16:00 local time today
auto order = std::make_shared<Order>(
    OrderType::GoodForDay,
    12348,
    Side::Sell,
    75,    // Price
    200    // Quantity
);

auto trades = orderbook.AddOrder(order);
// If not filled by 16:00 local time today:
//   - Remaining quantity automatically cancelled
//   - Background pruning thread handles expiration
//   - New order can be added tomorrow with same ID
```

---

### 5. **Market**

Orders execute immediately at best available prices.

**Characteristics:**

- No price specified (uses NaN as sentinel value)
- Executes as market order against current best bid/ask
- Most aggressive order type
- Common for urgent execution

**Example:**

```cpp
// Buy immediately at market price
auto order = std::make_shared<Order>(
    12349,
    Side::Buy,
    150    // Quantity (no price specified)
);

auto trades = orderbook.AddOrder(order);
// Will execute against ask orders starting from best price
// If 150 shares available: fully filled at various prices
// If fewer available: partially filled and cancelled

// Converting to limit order after creation:
order->ToGoodTillCancel(55);  // Now a GTC limit order at price 55
```

---

## Order Sides

The orderbook supports two sides:

```cpp
enum class Side {
    Buy,   // Buyer (demand side)
    Sell   // Seller (supply side)
};
```

### Buy Orders

- Added to the bid side of the book
- Sorted by price descending (highest bid first)
- Match against sell orders from lowest price up

### Sell Orders

- Added to the ask side of the book
- Sorted by price ascending (lowest ask first)
- Match against buy orders from highest price down

---

## Type Definitions

All type definitions are centralized in `Usings.h`:

```cpp
using Price = std::int32_t;           // Price in cents/smallest units
using Quantity = std::uint32_t;       // Number of shares/contracts
using OrderId = std::uint64_t;        // Unique order identifier
using OrderIds = std::vector<OrderId>; // Collection of order IDs

// Used in collections
using OrderPointer = std::shared_ptr<Order>;
using OrderPointers = std::list<OrderPointer>;
using Trades = std::vector<Trade>;
using LevelInfos = std::vector<LevelInfo>;
```

### Type Characteristics:

- **Price (int32_t)**: Supports prices from -2.14B to +2.14B (represent cents for stock prices)
- **Quantity (uint32_t)**: Supports 0 to 4.29B shares/contracts
- **OrderId (uint64_t)**: Supports 0 to 18.4 quintillion unique orders

---

## API Reference

### Orderbook Methods

#### `Trades AddOrder(OrderPointer order)`

Add a new order to the orderbook and attempt to match it.

**Parameters:**

- `order`: Shared pointer to an Order object

**Returns:**

- `Trades`: Vector of trades that executed as a result

**Example:**

```cpp
Orderbook orderbook;

auto buyOrder = std::make_shared<Order>(
    OrderType::GoodTillCancel,
    1001,
    Side::Buy,
    100,
    50
);

auto trades = orderbook.AddOrder(buyOrder);
std::cout << "Executed " << trades.size() << " trades" << std::endl;
```

---

#### `void CancelOrder(OrderId orderId)`

Cancel an order that is currently in the book.

**Parameters:**

- `orderId`: ID of the order to cancel

**Example:**

```cpp
Orderbook orderbook;

auto order = std::make_shared<Order>(
    OrderType::GoodTillCancel,
    5001,
    Side::Buy,
    150,
    100
);

orderbook.AddOrder(order);
// ... time passes ...
orderbook.CancelOrder(5001);  // Cancel the order
```

---

#### `Trades ModifyOrder(OrderModify order)`

Modify an existing order (typically price and/or quantity).

**Parameters:**

- `order`: OrderModify object containing new parameters

**Returns:**

- `Trades`: Trades resulting from the modification

**Implementation Detail:**
The modification cancels the original order and adds a new order with the same ID but new parameters.

**Example:**

```cpp
Orderbook orderbook;

// Create and add initial order
auto order = std::make_shared<Order>(
    OrderType::GoodTillCancel,
    6001,
    Side::Buy,
    120,
    100
);
orderbook.AddOrder(order);

// Modify the order: raise price to 130, increase quantity to 150
OrderModify modification(6001, Side::Buy, 130, 150);
auto trades = orderbook.ModifyOrder(modification);
```

---

#### `std::size_t Size() const`

Get the total number of orders currently in the book.

**Returns:**

- `std::size_t`: Total order count across all price levels

**Example:**

```cpp
Orderbook orderbook;
// ... add orders ...
std::cout << "Total orders: " << orderbook.Size() << std::endl;
```

---

#### `OrderbookLevelInfos GetOrderInfos() const`

Retrieve current bid and ask levels with aggregated information.

**Returns:**

- `OrderbookLevelInfos`: Object containing bid and ask levels

**Example:**

```cpp
Orderbook orderbook;
// ... add orders ...

auto levelInfos = orderbook.GetOrderInfos();

std::cout << "=== BIDS ===" << std::endl;
for (const auto& level : levelInfos.GetBids()) {
    std::cout << "Price: " << level.price_
              << ", Quantity: " << level.quantity_ << std::endl;
}

std::cout << "=== ASKS ===" << std::endl;
for (const auto& level : levelInfos.GetAsks()) {
    std::cout << "Price: " << level.price_
              << ", Quantity: " << level.quantity_ << std::endl;
}
```

---

## Code Examples

### Example 1: Basic Order Entry and Cancellation

```cpp
#include "Orderbook.h"
#include <iostream>

int main() {
    Orderbook orderbook;

    // Add a limit buy order
    auto buyOrder = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        1001,
        Side::Buy,
        100,  // Price 100
        50    // Quantity 50
    );

    auto trades = orderbook.AddOrder(buyOrder);
    std::cout << "Added buy order, trades: " << trades.size() << std::endl;

    // Check orderbook state
    std::cout << "Orders in book: " << orderbook.Size() << std::endl;

    // Cancel the order
    orderbook.CancelOrder(1001);
    std::cout << "Orders after cancellation: " << orderbook.Size() << std::endl;

    return 0;
}
```

---

### Example 2: Order Matching Scenario

```cpp
#include "Orderbook.h"
#include <iostream>

int main() {
    Orderbook orderbook;

    // Add sell order first (no match yet)
    auto sellOrder = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        2001,
        Side::Sell,
        100,   // Ask at price 100
        100    // 100 shares
    );
    orderbook.AddOrder(sellOrder);
    std::cout << "Added ask: price=100, qty=100" << std::endl;
    std::cout << "Orders in book: " << orderbook.Size() << std::endl;

    // Add buy order that matches
    auto buyOrder = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        2002,
        Side::Buy,
        100,   // Bid at price 100
        100    // 100 shares
    );

    auto trades = orderbook.AddOrder(buyOrder);
    std::cout << "\nAdded bid: price=100, qty=100" << std::endl;
    std::cout << "Trades executed: " << trades.size() << std::endl;

    // Print trade details
    for (size_t i = 0; i < trades.size(); ++i) {
        const auto& trade = trades[i];
        const auto& bid = trade.GetBidTrade();
        const auto& ask = trade.GetAskTrade();

        std::cout << "\nTrade #" << (i + 1) << std::endl;
        std::cout << "  Bid Order: " << bid.orderId_
                  << " @ " << bid.price_
                  << " x " << bid.quantity_ << std::endl;
        std::cout << "  Ask Order: " << ask.orderId_
                  << " @ " << ask.price_
                  << " x " << ask.quantity_ << std::endl;
    }

    std::cout << "\nOrders remaining: " << orderbook.Size() << std::endl;

    return 0;
}
```

---

### Example 3: Working with Different Order Types

```cpp
#include "Orderbook.h"
#include <iostream>

void printTrades(const Trades& trades) {
    for (const auto& trade : trades) {
        std::cout << "Trade: " << trade.GetBidTrade().orderId_
                  << " <-> " << trade.GetAskTrade().orderId_
                  << " @ " << trade.GetBidTrade().price_ << std::endl;
    }
}

int main() {
    Orderbook orderbook;

    // Scenario 1: GoodTillCancel - persists in book
    std::cout << "=== GoodTillCancel Order ===" << std::endl;
    auto gtcOrder = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        3001,
        Side::Sell,
        150,
        200
    );
    orderbook.AddOrder(gtcOrder);
    std::cout << "Added GTC order, book size: " << orderbook.Size() << std::endl;

    // Scenario 2: FillAndKill - partial fill acceptable
    std::cout << "\n=== FillAndKill Order ===" << std::endl;
    auto fakOrder = std::make_shared<Order>(
        OrderType::FillAndKill,
        3002,
        Side::Buy,
        150,
        50  // Only 50 available at 150, rest will be cancelled
    );
    auto trades = orderbook.AddOrder(fakOrder);
    printTrades(trades);
    std::cout << "Book size after FAK: " << orderbook.Size() << std::endl;

    // Scenario 3: FillOrKill - all or nothing
    std::cout << "\n=== FillOrKill Order (insufficient liquidity) ===" << std::endl;
    auto fokOrder = std::make_shared<Order>(
        OrderType::FillOrKill,
        3003,
        Side::Buy,
        150,
        500  // Too much, will be rejected completely
    );
    trades = orderbook.AddOrder(fokOrder);
    std::cout << "FOK trades: " << trades.size() << std::endl;

    // Scenario 4: Market Order
    std::cout << "\n=== Market Order ===" << std::endl;
    auto marketOrder = std::make_shared<Order>(
        3004,
        Side::Buy,
        75
    );
    trades = orderbook.AddOrder(marketOrder);
    printTrades(trades);

    return 0;
}
```

---

### Example 4: Order Book Snapshot

```cpp
#include "Orderbook.h"
#include <iostream>
#include <iomanip>

int main() {
    Orderbook orderbook;

    // Build a simple order book
    std::vector<std::tuple<OrderType, Side, Price, Quantity, OrderId>> orders = {
        {OrderType::GoodTillCancel, Side::Sell, 105, 100, 1},
        {OrderType::GoodTillCancel, Side::Sell, 104, 150, 2},
        {OrderType::GoodTillCancel, Side::Sell, 103, 200, 3},
        {OrderType::GoodTillCancel, Side::Buy,  102, 100, 4},
        {OrderType::GoodTillCancel, Side::Buy,  101, 150, 5},
        {OrderType::GoodTillCancel, Side::Buy,  100, 200, 6},
    };

    for (const auto& [type, side, price, qty, id] : orders) {
        auto order = std::make_shared<Order>(type, id, side, price, qty);
        orderbook.AddOrder(order);
    }

    // Get and display order book
    auto levelInfos = orderbook.GetOrderInfos();

    std::cout << std::setw(20) << "ASKS"
              << std::setw(20) << "Spread"
              << std::setw(20) << "BIDS" << std::endl;
    std::cout << std::string(60, '-') << std::endl;

    const auto& asks = levelInfos.GetAsks();
    const auto& bids = levelInfos.GetBids();

    size_t maxLevels = std::max(asks.size(), bids.size());

    for (size_t i = 0; i < maxLevels; ++i) {
        if (i < asks.size()) {
            std::cout << std::setw(10) << asks[asks.size() - 1 - i].price_
                      << "x" << std::setw(8) << asks[asks.size() - 1 - i].quantity_;
        } else {
            std::cout << std::setw(20) << "";
        }

        std::cout << std::setw(20) << "";

        if (i < bids.size()) {
            std::cout << std::setw(8) << bids[i].quantity_
                      << "x" << std::setw(10) << bids[i].price_;
        }
        std::cout << std::endl;
    }

    return 0;
}
```

---

### Example 5: Modifying Orders

```cpp
#include "Orderbook.h"
#include <iostream>

int main() {
    Orderbook orderbook;

    // Create initial order
    auto order = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        5001,
        Side::Buy,
        100,
        100
    );

    orderbook.AddOrder(order);
    std::cout << "Added order: Buy 100 @ 100, Total orders: "
              << orderbook.Size() << std::endl;

    // Modify order: increase price and quantity
    OrderModify modification(
        5001,              // Order ID
        Side::Buy,
        105,               // New price
        150                // New quantity
    );

    auto trades = orderbook.ModifyOrder(modification);

    std::cout << "Modified order: Buy 150 @ 105" << std::endl;
    std::cout << "Trades from modification: " << trades.size() << std::endl;
    std::cout << "Total orders: " << orderbook.Size() << std::endl;

    return 0;
}
```

---

## Building the Project

### Requirements

- **A C++26-capable compiler**: a recent Clang (developed on Apple Clang 21) or GCC 14+. The code uses `std::format`, so the standard library must support it
- **CMake 3.25+** (the first version that accepts `CXX_STANDARD 26`)
- **Make or Ninja**
- For the terminal view: macOS or Linux. FTXUI and googletest are downloaded by CMake on first configure, so the first build needs network access

### Build Steps

```bash
git clone https://github.com/Expressoouu/orderbook.git
cd orderbook
cmake -S . -B build
cmake --build build
```

This builds three targets:

| Target | What it is |
| --- | --- |
| `Orderbook` | The engine's small entry point (`main.cpp`) |
| `OrderbookTest` | The Google Test suite (see [Testing](#testing)) |
| `OrderbookTUI` | The [terminal market view](#terminal-market-view). Not built on Windows |

```bash
./build/OrderbookTUI          # the live terminal view
```

On Windows (MSVC) the engine and tests build, the terminal view is skipped:

```bash
cmake -S . -B build
cmake --build build --config Release
```

### Build Configurations

The build defaults to **Release**, because latency figures from an unoptimised build mean nothing. To override it:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug   # symbols, no optimisation
cmake --build build --verbose
```

After changing any source file, run `cmake --build build` again. A previously built `./build/OrderbookTUI` does not update itself.

---

## Testing

The project includes a comprehensive test suite using **Google Test framework**.

### Test Structure

Test cases are organized by functionality:

- **Cancel_Success.txt** - Tests successful order cancellation
- **Match_FillAndKill.txt** - Tests FillAndKill order behavior
- **Match_FillAndKill_Remainder.txt** - Regression test: a FillAndKill that only partly fills must have its remainder cancelled (this used to deadlock the engine)
- **Match_FillOrKill_Hit.txt** - Tests successful FillOrKill execution
- **Match_FillOrKill_Miss.txt** - Tests FillOrKill rejection
- **Match_GoodTillCancel.txt** - Tests GoodTillCancel order persistence
- **Match_Market.txt** - Tests market order execution
- **Modify_Side.txt** - Tests order modification

### Test Format

Test files follow a structured format with actions and expected results:

```
A <OrderType> <Side> <Price> <Quantity> <OrderId>  # Add order
C <OrderId>                                          # Cancel order
M <OrderId> <Side> <Price> <Quantity>               # Modify order
R <AllCount> <BidCount> <AskCount>                  # Result assertion
```

### Running Tests

```bash
cmake -S . -B build
cmake --build build

# Run all tests (ctest runs them from OrderbookTest/, where TestFiles/ lives)
cd build && ctest --output-on-failure
```

The test binary reads `TestFiles/` relative to the working directory, so if you run `OrderbookTest` by hand, run it from the `OrderbookTest/` folder. Result lines in the scenario files must be the very last bytes of the file, with no trailing newline.

### Example Test Execution

```cpp
// test.cpp excerpt
TEST(OrderbookTests, GoodTillCancelOrder) {
    Orderbook orderbook;

    // Test that GTC orders persist in the book
    auto order = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        1001,
        Side::Buy,
        100,
        50
    );

    orderbook.AddOrder(order);
    EXPECT_EQ(orderbook.Size(), 1);

    // Partial fill shouldn't remove order
    auto sellOrder = std::make_shared<Order>(
        OrderType::GoodTillCancel,
        1002,
        Side::Sell,
        100,
        25  // Partial fill
    );

    orderbook.AddOrder(sellOrder);
    EXPECT_EQ(orderbook.Size(), 1);  // Original buy order still there with 25 qty
}
```

---

## Architecture and Design

### Design Patterns Used

#### 1. **Shared Pointer Pattern**

All orders are managed through `std::shared_ptr<Order>` for safe memory management.

```cpp
using OrderPointer = std::shared_ptr<Order>;
```

#### 2. **Aggregate Order Storage**

- **Bids Map**: `std::map<Price, OrderPointers, std::greater<Price>>`
  - Sorts bids descending (highest first)
  - Each price contains list of orders at that price
- **Asks Map**: `std::map<Price, OrderPointers, std::less<Price>>`
  - Sorts asks ascending (lowest first)
  - Maintains price-time priority

#### 3. **Fast Order Lookup**

- **Order Index**: `std::unordered_map<OrderId, OrderEntry>`
  - O(1) lookup by order ID
  - Stores iterator to order location for fast removal

#### 4. **Level Data Tracking**

- **Level Map**: `std::unordered_map<Price, LevelData>`
  - Tracks aggregate quantity and order count per price
  - Used for fast orderbook snapshots

### Order Matching Algorithm

```
while (bidPrice >= askPrice && bids exist && asks exist):
    - Get best bid and best ask
    - Match quantity = min(bid remaining, ask remaining)
    - Fill both orders with matched quantity
    - Remove completely filled orders
    - Record trade with both sides' info
    - Update level data
```

**Time Complexity:**

- Add order: O(log n) for tree insertion + O(1) matching attempts
- Cancel order: O(1) lookup + O(log n) tree removal
- Get snapshot: O(n) to traverse all price levels

---

## Thread Safety

### Synchronization Strategy

The orderbook uses a **single mutex** protecting the core order structures:

```cpp
mutable std::mutex ordersMutex_;
std::atomic<bool> shutdown_;
std::condition_variable shutdownConditionVariable_;
```

### Protected Operations

All modifications are protected:

```cpp
std::scoped_lock ordersLock{ ordersMutex_ };
// Perform order book operations
```

### Background Thread

A dedicated thread prunes GoodForDay orders:

```cpp
std::thread ordersPruneThread_;

void PruneGoodForDayOrders() {
    // Calculates time until market close (16:00 local time)
    // Waits for expiration time
    // Automatically cancels all GFD orders
}
```

Read methods (`Size()` and `GetOrderInfos()`) take the same lock, so a display thread can read the book while another thread trades.

### Usage Example

```cpp
// Safe concurrent access
auto addThread1 = std::thread([&]() {
    auto order = std::make_shared<Order>(...);
    orderbook.AddOrder(order);
});

auto addThread2 = std::thread([&]() {
    auto order = std::make_shared<Order>(...);
    orderbook.AddOrder(order);
});

addThread1.join();
addThread2.join();
// No race conditions - all operations serialized by mutex
```

---

## Performance Considerations

### Optimization Techniques

#### 1. **Map-based Storage**

- Bids and asks stored in `std::map` for O(log n) best price access
- Price-sorted automatically
- Intrusive list for orders at each price

#### 2. **Order Indexing**

- Unordered map provides O(1) lookup by order ID
- Iterator stored for O(1) removal without search

#### 3. **Level Data Caching**

- Quantity and count per price maintained incrementally
- Snapshot generation avoids recalculation

#### 4. **Memory Efficiency**

- Orders stored once with multiple reference pointers
- No data duplication across structures
- Shared_ptr enables safe cleanup

### Typical Performance

| Operation    | Time Complexity     | Notes                                                       |
| ------------ | ------------------- | ----------------------------------------------------------- |
| Add Order    | O(log n) + matching | Matching is typically O(1) to O(m) where m = matched orders. A FillOrKill also scans every price level first |
| Cancel Order | O(log n)            | Hash lookup + tree removal                                  |
| Modify Order | O(log n)            | Cancel + add new order                                      |
| Get Snapshot | O(n)                | n = resting orders: each level's quantity is summed on demand |
| Size Query   | O(1)                | Direct map size                                             |

### Scalability

Measured with the [terminal market view](#measured-performance) on a MacBook Air, Release build:

- **Throughput:** roughly 1.3 million operations per second sustained in stress mode, peaking above 2 million, with the book growing to about a million resting orders.
- **Per-call latency:** median under a microsecond for most operations; the tail (p99.9, max) is dominated by lock waits and by order types that touch many levels (FillOrKill, large market orders).
- **Snapshots are the cost to watch:** `GetOrderInfos()` is linear in the number of resting orders and holds the lock while it runs.

---

## Key Features Explained

### Price-Time Priority

Orders matching follows standard market conventions:

1. **Price Priority**: Better prices match first
   - Highest bids match before lower bids
   - Lowest asks match before higher asks

2. **Time Priority**: Same price, earlier orders match first
   - Order added first at price executes first
   - Implemented using `std::list` per price level

### Example:

```
Book State:
Bids:          Asks:
105 x 100      103 x 50
105 x 50       104 x 100
104 x 75       105 x 200

New Buy Order at 104 x 150:
- Matches against 103 x 50 (50 shares)
- Matches against 104 x 100 (100 shares)
- Remaining 0 shares
- Removes matched asks

New Bid State:
105 x 100
105 x 50
104 x 75
104 x 150 (new order partially filled)
```

---

## Common Workflows

### Workflow 1: Simple Trade Execution

```cpp
Orderbook book;

// Someone wants to buy
auto buy = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Buy, 100, 10);
book.AddOrder(buy);  // Added to book

// Someone wants to sell at same price
auto sell = std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 100, 10);
auto trades = book.AddOrder(sell);  // Executes immediately

// Check results
for (const auto& trade : trades) {
    std::cout << "Executed!" << std::endl;
}
```

### Workflow 2: Partial Fill with Order Modification

```cpp
Orderbook book;

// Buy order for 100
auto buy = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Buy, 100, 100);
book.AddOrder(buy);

// Sell 60 shares
auto sell = std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 100, 60);
book.AddOrder(sell);  // Buy order now has 40 qty remaining

// Increase order size and price
OrderModify mod(1, Side::Buy, 105, 150);
book.ModifyOrder(mod);  // Cancels old, adds new for 150 @ 105
```

---

## Error Handling

The system includes error handling for:

- **Invalid Fill Amounts**: Orders cannot be filled more than remaining quantity

  ```cpp
  order->Fill(999);  // Throws if 999 > remaining quantity
  ```

- **Invalid Price Changes**: Only market orders can change type
  ```cpp
  order->ToGoodTillCancel(50);  // Throws if not a market order
  ```

---

## Conclusion

This orderbook implementation provides:

The system is suitable for:

- Financial exchanges
- Trading platforms
- Market simulation
- Educational purposes
- High-frequency trading components

---

## Future Enhancements

Possible improvements:

- [ ] Persistent order storage
- [ ] Order book snapshots and history
- [ ] Advanced order types (Stop, Iceberg, etc.)
- [ ] Multi-asset support
- [x] **Performance metrics and monitoring** (latency percentiles, throughput, integrity check; see [Terminal Market View](#terminal-market-view))
- [x] Order book visualization (live depth ladder, trade tape and charts in the terminal)
- [ ] Backtesting framework integration

---

## License

## Author

**Siddhant Sarkar<br>**
https://itsmesonny.vercel.app

## Contact

siddhant.sarkar999@gmail.com
