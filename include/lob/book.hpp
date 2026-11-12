// The fast order book.
//
// Layout, chosen for the way real order flow behaves (almost all activity is within a few
// levels of the best price):
//   - each side is a vector of price levels sorted so that the best level is at the back.
//     Finding, adding or removing a level near the best price touches the end of one
//     contiguous array.
//   - orders live in one pooled array and are linked into a FIFO queue per level by
//     32-bit indices, so there is no allocation per order and cancel is O(1) once the
//     level is found.
//   - order id -> pool slot goes through a flat open-addressing hash map.
// Matching is strict price-time priority. Trades are appended to a vector the caller owns.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "lob/id_map.hpp"
#include "lob/types.hpp"

namespace lob {

class Book {
    static constexpr std::uint32_t kNone = UINT32_MAX;

    struct Order {
        OrderId id;
        Price price;
        Qty qty;
        std::uint32_t prev;
        std::uint32_t next;   // doubles as the free-list link
        Side side;
    };

    struct Level {
        Price key;            // price for bids, -price for asks: larger key = better level
        std::uint64_t qty;
        std::uint32_t head;
        std::uint32_t tail;
        std::uint32_t count;
    };

    std::vector<Order> pool_;
    std::uint32_t free_ = kNone;
    std::vector<Level> bids_, asks_;   // ascending key, best at the back
    IdMap ids_;

    static Price key_of(Side s, Price p) { return s == Side::Buy ? p : -p; }
    static Price price_of(Side s, Price key) { return s == Side::Buy ? key : -key; }
    std::vector<Level>& side(Side s) { return s == Side::Buy ? bids_ : asks_; }
    const std::vector<Level>& side(Side s) const { return s == Side::Buy ? bids_ : asks_; }

    // Position of the level with this key, or where it would be inserted. Scans a few
    // levels from the best price first, then falls back to binary search.
    static std::size_t locate(const std::vector<Level>& v, Price key) {
        std::size_t n = v.size();
        for (std::size_t back = 0; back < 8 && back < n; ++back) {
            std::size_t i = n - 1 - back;
            if (v[i].key == key) return i;
            if (v[i].key < key) return i + 1;
        }
        if (n <= 8) return 0;
        auto it = std::lower_bound(v.begin(), v.end() - 8, key, [](const Level& l, Price k) { return l.key < k; });
        return static_cast<std::size_t>(it - v.begin());
    }

    std::uint32_t alloc() {
        if (free_ != kNone) {
            std::uint32_t i = free_;
            free_ = pool_[i].next;
            return i;
        }
        pool_.emplace_back();
        return static_cast<std::uint32_t>(pool_.size() - 1);
    }

    void release(std::uint32_t i) {
        pool_[i].next = free_;
        free_ = i;
    }

    void unlink(Level& l, std::uint32_t i) {
        Order& o = pool_[i];
        if (o.prev != kNone) pool_[o.prev].next = o.next; else l.head = o.next;
        if (o.next != kNone) pool_[o.next].prev = o.prev; else l.tail = o.prev;
        --l.count;
    }

    void rest(OrderId id, Side s, Price price, Qty qty) {
        std::vector<Level>& v = side(s);
        Price key = key_of(s, price);
        std::size_t pos = locate(v, key);
        if (pos == v.size() || v[pos].key != key) v.insert(v.begin() + static_cast<std::ptrdiff_t>(pos), Level{key, 0, kNone, kNone, 0});
        Level& l = v[pos];
        std::uint32_t i = alloc();
        pool_[i] = Order{id, price, qty, l.tail, kNone, s};
        if (l.tail != kNone) pool_[l.tail].next = i; else l.head = i;
        l.tail = i;
        l.qty += qty;
        ++l.count;
        ids_.insert(id, i);
    }

    // True if the level at this key is at or inside the taker's limit.
    static bool crosses(Side taker, Price level_key, Price limit) {
        return taker == Side::Buy ? -level_key <= limit : level_key >= limit;
    }

    std::uint64_t available(Side taker, Price limit, std::uint64_t want) const {
        const std::vector<Level>& v = side(opposite(taker));
        std::uint64_t total = 0;
        for (std::size_t i = v.size(); i-- > 0 && total < want;) {
            if (!crosses(taker, v[i].key, limit)) break;
            total += v[i].qty;
        }
        return total;
    }

    Qty match(Side taker_side, OrderId taker, Price limit, Qty qty, Trades& out) {
        std::vector<Level>& v = side(opposite(taker_side));
        while (qty > 0 && !v.empty()) {
            Level& l = v.back();
            if (!crosses(taker_side, l.key, limit)) break;
            Price price = price_of(opposite(taker_side), l.key);
            while (qty > 0 && l.head != kNone) {
                std::uint32_t i = l.head;
                Order& maker = pool_[i];
                Qty fill = std::min(maker.qty, qty);
                out.push_back({maker.id, taker, price, fill});
                maker.qty -= fill;
                l.qty -= fill;
                qty -= fill;
                if (maker.qty == 0) {
                    ids_.erase(maker.id);
                    unlink(l, i);
                    release(i);
                }
            }
            if (l.count == 0) v.pop_back();
        }
        return qty;
    }

  public:
    explicit Book(std::size_t expected_orders = 1 << 16) : ids_(expected_orders) {
        pool_.reserve(expected_orders);
        bids_.reserve(1024);
        asks_.reserve(1024);
    }

    // Returns false and does nothing if the id is already resting, the size is zero, or a
    // fill-or-kill order cannot be filled in full.
    bool add_limit(OrderId id, Side s, Price price, Qty qty, Trades& out, TimeInForce tif = TimeInForce::GTC) {
        if (qty == 0 || ids_.find(id) != IdMap::npos) return false;
        if (tif == TimeInForce::FOK && available(s, price, qty) < qty) return false;
        Qty left = match(s, id, price, qty, out);
        if (left > 0 && tif == TimeInForce::GTC) rest(id, s, price, left);
        return true;
    }

    bool add_market(OrderId id, Side s, Qty qty, Trades& out) {
        if (qty == 0 || ids_.find(id) != IdMap::npos) return false;
        match(s, id, s == Side::Buy ? INT64_MAX : INT64_MIN + 1, qty, out);
        return true;
    }

    bool cancel(OrderId id) {
        std::uint32_t i = ids_.find(id);
        if (i == IdMap::npos) return false;
        Order& o = pool_[i];
        std::vector<Level>& v = side(o.side);
        std::size_t pos = locate(v, key_of(o.side, o.price));
        Level& l = v[pos];
        l.qty -= o.qty;
        unlink(l, i);
        if (l.count == 0) v.erase(v.begin() + static_cast<std::ptrdiff_t>(pos));
        ids_.erase(id);
        release(i);
        return true;
    }

    // Take `by` off an order's size. It keeps its place in the queue. Removing all of it cancels.
    bool reduce(OrderId id, Qty by) {
        std::uint32_t i = ids_.find(id);
        if (i == IdMap::npos || by == 0) return false;
        Order& o = pool_[i];
        if (by >= o.qty) return cancel(id);
        std::vector<Level>& v = side(o.side);
        v[locate(v, key_of(o.side, o.price))].qty -= by;
        o.qty -= by;
        return true;
    }

    // New price or size: the order goes to the back of the queue (and may trade).
    bool replace(OrderId id, Price price, Qty qty, Trades& out) {
        std::uint32_t i = ids_.find(id);
        if (i == IdMap::npos || qty == 0) return false;
        Side s = pool_[i].side;
        cancel(id);
        return add_limit(id, s, price, qty, out);
    }

    bool contains(OrderId id) const { return ids_.find(id) != IdMap::npos; }
    std::size_t size() const { return ids_.size(); }

    // Remaining size of a resting order, 0 if it is not in the book.
    Qty open_qty(OrderId id) const {
        std::uint32_t i = ids_.find(id);
        return i == IdMap::npos ? 0 : pool_[i].qty;
    }

    std::vector<LevelView> depth(Side s, std::size_t n) const {
        const std::vector<Level>& v = side(s);
        std::vector<LevelView> out;
        for (std::size_t i = v.size(); i-- > 0 && out.size() < n;) out.push_back({price_of(s, v[i].key), v[i].qty, v[i].count});
        return out;
    }

    // Ids of the orders resting at one price, first in the queue first.
    std::vector<OrderId> orders_at(Side s, Price price) const {
        const std::vector<Level>& v = side(s);
        std::vector<OrderId> out;
        std::size_t pos = locate(v, key_of(s, price));
        if (pos < v.size() && v[pos].key == key_of(s, price))
            for (std::uint32_t i = v[pos].head; i != kNone; i = pool_[i].next) out.push_back(pool_[i].id);
        return out;
    }

    bool best(Side s, Price& price, std::uint64_t& qty) const {
        const std::vector<Level>& v = side(s);
        if (v.empty()) return false;
        price = price_of(s, v.back().key);
        qty = v.back().qty;
        return true;
    }
};

}  // namespace lob
