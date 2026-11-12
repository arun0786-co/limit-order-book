// A deliberately simple order book: std::map of price levels, std::list of orders.
// It is slow and obviously correct. The fast book is tested against it on random order
// flow, operation by operation.
#pragma once

#include <functional>
#include <list>
#include <map>
#include <unordered_map>

#include "lob/types.hpp"

namespace lob {

class ReferenceBook {
    struct Order {
        OrderId id;
        Qty qty;
    };
    using Queue = std::list<Order>;
    struct Where {
        Side side;
        Price price;
        Queue::iterator it;
    };

    std::map<Price, Queue, std::greater<>> bids_;   // best (highest) first
    std::map<Price, Queue> asks_;                    // best (lowest) first
    std::unordered_map<OrderId, Where> index_;

    template <class Book>
    static std::uint64_t available(const Book& book, Side taker, Price limit) {
        std::uint64_t total = 0;
        for (const auto& [price, q] : book) {
            if (taker == Side::Buy ? price > limit : price < limit) break;
            for (const auto& o : q) total += o.qty;
        }
        return total;
    }

    template <class Book>
    Qty match(Book& book, Side taker_side, OrderId taker, Price limit, Qty qty, Trades& out) {
        while (qty > 0 && !book.empty()) {
            auto level = book.begin();
            if (taker_side == Side::Buy ? level->first > limit : level->first < limit) break;
            Queue& q = level->second;
            while (qty > 0 && !q.empty()) {
                Order& maker = q.front();
                Qty fill = maker.qty < qty ? maker.qty : qty;
                out.push_back({maker.id, taker, level->first, fill});
                maker.qty -= fill;
                qty -= fill;
                if (maker.qty == 0) {
                    index_.erase(maker.id);
                    q.pop_front();
                }
            }
            if (q.empty()) book.erase(level);
        }
        return qty;
    }

    template <class Book>
    static std::vector<LevelView> view(const Book& book, std::size_t n) {
        std::vector<LevelView> v;
        for (const auto& [price, q] : book) {
            if (v.size() == n) break;
            std::uint64_t total = 0;
            for (const auto& o : q) total += o.qty;
            v.push_back({price, total, static_cast<std::uint32_t>(q.size())});
        }
        return v;
    }

  public:
    bool add_limit(OrderId id, Side side, Price price, Qty qty, Trades& out, TimeInForce tif = TimeInForce::GTC) {
        if (qty == 0 || index_.count(id)) return false;
        if (tif == TimeInForce::FOK) {
            std::uint64_t can = side == Side::Buy ? available(asks_, side, price) : available(bids_, side, price);
            if (can < qty) return false;
        }
        Qty left = side == Side::Buy ? match(asks_, side, id, price, qty, out) : match(bids_, side, id, price, qty, out);
        if (left > 0 && tif == TimeInForce::GTC) {
            if (side == Side::Buy) {
                Queue& q = bids_[price];
                q.push_back({id, left});
                index_[id] = {side, price, std::prev(q.end())};
            } else {
                Queue& q = asks_[price];
                q.push_back({id, left});
                index_[id] = {side, price, std::prev(q.end())};
            }
        }
        return true;
    }

    bool add_market(OrderId id, Side side, Qty qty, Trades& out) {
        if (qty == 0 || index_.count(id)) return false;
        if (side == Side::Buy) match(asks_, side, id, INT64_MAX, qty, out);
        else match(bids_, side, id, INT64_MIN, qty, out);
        return true;
    }

    bool cancel(OrderId id) {
        auto f = index_.find(id);
        if (f == index_.end()) return false;
        Where w = f->second;
        index_.erase(f);
        if (w.side == Side::Buy) {
            auto lvl = bids_.find(w.price);
            lvl->second.erase(w.it);
            if (lvl->second.empty()) bids_.erase(lvl);
        } else {
            auto lvl = asks_.find(w.price);
            lvl->second.erase(w.it);
            if (lvl->second.empty()) asks_.erase(lvl);
        }
        return true;
    }

    // Take `by` off an order's size. It keeps its place in the queue. Removing all of it cancels.
    bool reduce(OrderId id, Qty by) {
        auto f = index_.find(id);
        if (f == index_.end() || by == 0) return false;
        if (by >= f->second.it->qty) return cancel(id);
        f->second.it->qty -= by;
        return true;
    }

    // New price or a larger size: the order goes to the back of the queue (and may trade).
    bool replace(OrderId id, Price price, Qty qty, Trades& out) {
        auto f = index_.find(id);
        if (f == index_.end() || qty == 0) return false;
        Side side = f->second.side;
        cancel(id);
        return add_limit(id, side, price, qty, out);
    }

    bool contains(OrderId id) const { return index_.count(id) != 0; }
    std::size_t size() const { return index_.size(); }
    std::vector<LevelView> depth(Side side, std::size_t n) const { return side == Side::Buy ? view(bids_, n) : view(asks_, n); }
};

}  // namespace lob
