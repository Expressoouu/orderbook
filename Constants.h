#pragma once

#include <limits>

#include "Usings.h"

// Global constants.
struct Constants
{
    // Sentinel price for market orders, which have no limit price until they hit the book.
    // Note: Price is an integer type, so quiet_NaN() is 0 here.
    static const Price InvalidPrice = std::numeric_limits<Price>::quiet_NaN();
};
