#pragma once

#include "Usings.h"

// One side's view of a fill: which order, at what price, for how much.
struct TradeInfo
{
    OrderId orderId_;
    Price price_;
    Quantity quantity_;
};

