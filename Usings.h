#pragma once

#include <vector>

// Core scalar types shared across the book.
// Price is signed integer ticks (no floating point, so levels compare exactly).
using Price = std::int32_t;
using Quantity = std::uint32_t;
using OrderId = std::uint64_t;
// Batch of ids, used when cancelling many orders at once.
using OrderIds = std::vector<OrderId>;
