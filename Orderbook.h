#pragma once

#include <map>
#include <unordered_map>
#include <thread>
#include <condition_variable>
#include <mutex>

#include "Usings.h"
#include "Order.h"
#include "OrderModify.h"
#include "OrderbookLevelInfos.h"
#include "Trade.h"

// Limit order book with price-time priority matching.
// Public methods are thread-safe: they serialise on one mutex. A background thread
// cancels GoodForDay orders at 16:00 local time each day.
class Orderbook
{
private:

    // Index entry: the order plus its position in its price-level queue, so cancel is O(1).
    struct OrderEntry
    {
        OrderPointer order_{ nullptr };
        OrderPointers::iterator location_;
    };

    // Running totals per price, used by CanFullyFill without walking every order.
    struct LevelData
    {
        Quantity quantity_{ }; // Total remaining quantity at this price.
        Quantity count_{ };    // Number of orders at this price.

        enum class Action
        {
            Add,
            Remove,
            Match,
        };
    };

    std::unordered_map<Price, LevelData> data_;
    // Bids sorted highest first, asks lowest first, so begin() is always the best price.
    std::map<Price, OrderPointers, std::greater<Price>> bids_;
    std::map<Price, OrderPointers, std::less<Price>> asks_;
    std::unordered_map<OrderId, OrderEntry> orders_; // Lookup by id.
    mutable std::mutex ordersMutex_; // Guards every container above.
    std::condition_variable shutdownConditionVariable_;
    std::atomic<bool> shutdown_{ false };
    // Must stay last: the thread starts in the constructor and uses the members above.
    std::thread ordersPruneThread_;

    // Prune thread body: sleeps until the next 16:00, then cancels all GoodForDay orders.
    void PruneGoodForDayOrders();

    // Cancels a batch under one lock.
    void CancelOrders(OrderIds orderIds);
    // Cancels one order. Caller must already hold ordersMutex_.
    void CancelOrderInternal(OrderId orderId);

    // Hooks that keep data_ in step with the book when orders are cancelled, added or matched.
    void OnOrderCancelled(OrderPointer order);
    void OnOrderAdded(OrderPointer order);
    void OnOrderMatched(Price price, Quantity quantity, bool isFullyFilled);
    void UpdateLevelData(Price price, Quantity quantity, LevelData::Action action);

    // True if the opposite side has enough quantity at acceptable prices (for FillOrKill).
    bool CanFullyFill(Side side, Price price, Quantity quantity) const;
    // True if an order at this price would cross the best opposite price.
    bool CanMatch(Side side, Price price) const;
    // Matches crossed levels until the book no longer crosses. Caller holds the lock.
    Trades MatchOrders();

public:

    Orderbook();
    Orderbook(const Orderbook&) = delete;
    void operator=(const Orderbook&) = delete;
    Orderbook(Orderbook&&) = delete;
    void operator=(Orderbook&&) = delete;
    ~Orderbook();

    // Adds an order and returns any trades it caused. Duplicate ids, unfillable
    // FillAndKill/FillOrKill orders, and market orders with no opposite side return no trades
    // and are not added.
    Trades AddOrder(OrderPointer order);
    // Removes an order by id. Unknown ids are ignored.
    void CancelOrder(OrderId orderId);
    // Replaces an order (cancel + re-add), so it loses its time priority.
    Trades ModifyOrder(OrderModify order);

    // Number of resting orders.
    std::size_t Size() const;
    // Snapshot of aggregated bid and ask levels.
    OrderbookLevelInfos GetOrderInfos() const;
};

