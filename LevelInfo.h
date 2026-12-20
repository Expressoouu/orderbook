#pragma once

#include "Usings.h"

// Aggregate view of one price level: total remaining quantity at that price.
struct LevelInfo
{
    Price price_;
    Quantity quantity_;
};

// A side of the book as a list of levels (best price first).
using LevelInfos = std::vector<LevelInfo>;
