// Shared types for both order book implementations.
#pragma once

#include <cstdint>
#include <vector>

namespace lob {

using OrderId = std::uint64_t;
using Price = std::int64_t;    // integer ticks; the caller decides what one tick is
using Qty = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

inline Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

// What happens to the part of an order that does not trade at once.
enum class TimeInForce : std::uint8_t {
    GTC,   // rests in the book
    IOC,   // cancelled
    FOK,   // the whole order trades at once or nothing does
};

struct Trade {
    OrderId maker;   // the resting order
    OrderId taker;   // the incoming order
    Price price;     // always the resting order's price
    Qty qty;

    bool operator==(const Trade&) const = default;
};

struct LevelView {
    Price price;
    std::uint64_t qty;
    std::uint32_t orders;

    bool operator==(const LevelView&) const = default;
};

using Trades = std::vector<Trade>;

}  // namespace lob
