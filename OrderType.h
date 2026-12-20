#pragma once

// How an order behaves when it is added and while it rests.
enum class OrderType
{
	GoodTillCancel, // Rests on the book until filled or cancelled.
	FillAndKill,    // Fills what it can immediately; any remainder is cancelled.
	FillOrKill,     // Fills completely immediately, or is rejected without trading.
	GoodForDay,     // Like GoodTillCancel, but pruned at 16:00 local time.
	Market,         // No limit price; priced at the worst opposite level, then treated as GoodTillCancel.
};
