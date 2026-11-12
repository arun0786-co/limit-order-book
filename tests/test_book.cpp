// Unit tests. Every test runs against both books through a template, so the reference
// implementation is held to the same rules as the fast one.
#include "check.hpp"
#include "lob/book.hpp"
#include "lob/id_map.hpp"
#include "lob/reference_book.hpp"

using namespace lob;
using enum Side;

template <class B>
static void price_time_priority() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 101, 10, t);
    b.add_limit(2, Sell, 100, 10, t);   // better price
    b.add_limit(3, Sell, 100, 10, t);   // same price, later
    CHECK(t.empty());
    b.add_limit(4, Buy, 101, 25, t);
    CHECK((t == Trades{{2, 4, 100, 10}, {3, 4, 100, 10}, {1, 4, 101, 5}}));
    CHECK((b.depth(Sell, 5) == std::vector<LevelView>{{101, 5, 1}}));
    CHECK(b.depth(Buy, 5).empty());
    CHECK(!b.contains(2) && !b.contains(3) && b.contains(1) && !b.contains(4));
}

template <class B>
static void trade_at_resting_price() {
    B b;
    Trades t;
    b.add_limit(1, Buy, 100, 5, t);
    b.add_limit(2, Sell, 95, 5, t);     // would sell down to 95, trades at the bid of 100
    CHECK((t == Trades{{1, 2, 100, 5}}));
    CHECK(b.size() == 0);
}

template <class B>
static void partial_fill_rests_remainder() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 100, 4, t);
    b.add_limit(2, Buy, 100, 10, t);
    CHECK((t == Trades{{1, 2, 100, 4}}));
    CHECK((b.depth(Buy, 1) == std::vector<LevelView>{{100, 6, 1}}));
    CHECK(b.depth(Sell, 1).empty());
}

template <class B>
static void no_cross_no_trade() {
    B b;
    Trades t;
    b.add_limit(1, Buy, 99, 5, t);
    b.add_limit(2, Sell, 100, 5, t);
    CHECK(t.empty() && b.size() == 2);
}

template <class B>
static void market_order_walks_the_book_and_never_rests() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 100, 5, t);
    b.add_limit(2, Sell, 102, 5, t);
    b.add_market(3, Buy, 100, t);
    CHECK((t == Trades{{1, 3, 100, 5}, {2, 3, 102, 5}}));
    CHECK(b.size() == 0 && !b.contains(3));
    t.clear();
    CHECK(b.add_market(4, Sell, 10, t));   // empty book: accepted, nothing happens
    CHECK(t.empty() && b.size() == 0);
}

template <class B>
static void immediate_or_cancel() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 100, 5, t);
    b.add_limit(2, Buy, 100, 8, t, TimeInForce::IOC);
    CHECK((t == Trades{{1, 2, 100, 5}}));
    CHECK(b.size() == 0);                  // the unfilled 3 did not rest
}

template <class B>
static void fill_or_kill() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 100, 5, t);
    b.add_limit(2, Sell, 101, 5, t);
    CHECK(!b.add_limit(3, Buy, 100, 8, t, TimeInForce::FOK));   // only 5 available at 100
    CHECK(t.empty() && b.size() == 2);
    CHECK(b.add_limit(4, Buy, 101, 8, t, TimeInForce::FOK));
    CHECK((t == Trades{{1, 4, 100, 5}, {2, 4, 101, 3}}));
    CHECK((b.depth(Sell, 1) == std::vector<LevelView>{{101, 2, 1}}));
}

template <class B>
static void cancel_removes_and_frees_the_level() {
    B b;
    Trades t;
    b.add_limit(1, Buy, 100, 5, t);
    b.add_limit(2, Buy, 100, 7, t);
    b.add_limit(3, Buy, 99, 1, t);
    CHECK(b.cancel(1));
    CHECK(!b.cancel(1));                   // twice
    CHECK(!b.cancel(42));                  // unknown
    CHECK((b.depth(Buy, 5) == std::vector<LevelView>{{100, 7, 1}, {99, 1, 1}}));
    CHECK(b.cancel(2));
    CHECK((b.depth(Buy, 5) == std::vector<LevelView>{{99, 1, 1}}));
    b.add_limit(4, Sell, 99, 1, t);
    CHECK((t == Trades{{3, 4, 99, 1}}));
}

template <class B>
static void cancel_in_the_middle_keeps_queue_order() {
    B b;
    Trades t;
    for (OrderId id = 1; id <= 4; ++id) b.add_limit(id, Sell, 100, 1, t);
    b.cancel(2);
    b.add_market(9, Buy, 3, t);
    CHECK((t == Trades{{1, 9, 100, 1}, {3, 9, 100, 1}, {4, 9, 100, 1}}));
}

template <class B>
static void reduce_keeps_priority_replace_loses_it() {
    B b;
    Trades t;
    b.add_limit(1, Sell, 100, 10, t);
    b.add_limit(2, Sell, 100, 10, t);
    CHECK(b.reduce(1, 4));
    CHECK((b.depth(Sell, 1) == std::vector<LevelView>{{100, 16, 2}}));
    b.add_market(7, Buy, 1, t);
    CHECK((t == Trades{{1, 7, 100, 1}}));  // order 1 is still first
    t.clear();
    CHECK(b.replace(1, 100, 5, t));        // same price, but re-queued
    b.add_market(8, Buy, 1, t);
    CHECK((t == Trades{{2, 8, 100, 1}}));  // now order 2 is first
    CHECK(b.reduce(2, 100));               // more than it has: cancels
    CHECK(!b.contains(2));
    CHECK(!b.reduce(99, 1) && !b.reduce(1, 0));
}

template <class B>
static void replace_can_trade() {
    B b;
    Trades t;
    b.add_limit(1, Buy, 99, 5, t);
    b.add_limit(2, Sell, 101, 5, t);
    CHECK(b.replace(1, 101, 5, t));
    CHECK((t == Trades{{2, 1, 101, 5}}));
    CHECK(b.size() == 0);
}

template <class B>
static void rejects_duplicates_and_zero_size() {
    B b;
    Trades t;
    CHECK(b.add_limit(1, Buy, 100, 5, t));
    CHECK(!b.add_limit(1, Buy, 101, 5, t));
    CHECK(!b.add_limit(2, Buy, 100, 0, t));
    CHECK(!b.add_market(1, Sell, 5, t));
    CHECK(t.empty() && b.size() == 1);
}

template <class B>
static void depth_is_sorted_best_first_on_both_sides() {
    B b;
    Trades t;
    OrderId id = 0;
    for (Price p : {95, 99, 97, 90, 98, 96, 91, 94, 93, 92, 89, 88}) b.add_limit(++id, Buy, p, 1, t);
    for (Price p : {105, 101, 103, 110, 102, 104, 109, 106, 107, 108, 111, 112}) b.add_limit(++id, Sell, p, 1, t);
    auto bids = b.depth(Buy, 100), asks = b.depth(Sell, 100);
    CHECK(bids.size() == 12 && asks.size() == 12);
    for (std::size_t i = 1; i < 12; ++i) {
        CHECK(bids[i].price < bids[i - 1].price);
        CHECK(asks[i].price > asks[i - 1].price);
    }
    CHECK(bids[0].price == 99 && asks[0].price == 101);
    CHECK(b.depth(Buy, 3).size() == 3);
}

template <class B>
static void negative_prices_work() {      // spreads and some futures trade below zero
    B b;
    Trades t;
    b.add_limit(1, Buy, -5, 1, t);
    b.add_limit(2, Buy, -3, 1, t);
    b.add_limit(3, Sell, -4, 2, t);
    CHECK((t == Trades{{2, 3, -3, 1}}));
    CHECK((b.depth(Sell, 1) == std::vector<LevelView>{{-4, 1, 1}}));
    CHECK((b.depth(Buy, 1) == std::vector<LevelView>{{-5, 1, 1}}));
}

#define BOTH(fn) \
    TEST(fast_##fn) { fn<Book>(); } \
    TEST(reference_##fn) { fn<ReferenceBook>(); }

BOTH(price_time_priority)
BOTH(trade_at_resting_price)
BOTH(partial_fill_rests_remainder)
BOTH(no_cross_no_trade)
BOTH(market_order_walks_the_book_and_never_rests)
BOTH(immediate_or_cancel)
BOTH(fill_or_kill)
BOTH(cancel_removes_and_frees_the_level)
BOTH(cancel_in_the_middle_keeps_queue_order)
BOTH(reduce_keeps_priority_replace_loses_it)
BOTH(replace_can_trade)
BOTH(rejects_duplicates_and_zero_size)
BOTH(depth_is_sorted_best_first_on_both_sides)
BOTH(negative_prices_work)

TEST(id_map_insert_find_erase_with_growth) {
    IdMap m(4);
    for (std::uint64_t k = 0; k < 10000; ++k) m.insert(k * 7919, static_cast<std::uint32_t>(k));
    CHECK(m.size() == 10000);
    bool all = true;
    for (std::uint64_t k = 0; k < 10000; ++k) all &= m.find(k * 7919) == k;
    CHECK(all);
    for (std::uint64_t k = 0; k < 10000; k += 2) CHECK(m.erase(k * 7919));
    CHECK(!m.erase(0));
    bool ok = true;
    for (std::uint64_t k = 0; k < 10000; ++k) ok &= (m.find(k * 7919) == (k % 2 ? static_cast<std::uint32_t>(k) : IdMap::npos));
    CHECK(ok && m.size() == 5000);
}

TEST(order_slots_are_reused) {
    Book b(8);
    Trades t;
    for (int round = 0; round < 1000; ++round) {
        for (OrderId id = 1; id <= 8; ++id) b.add_limit(id, Buy, 100 + static_cast<Price>(id), 1, t);
        for (OrderId id = 1; id <= 8; ++id) CHECK(b.cancel(id));
    }
    CHECK(b.size() == 0 && b.depth(Buy, 1).empty());
}

int main() { return check::run_all(); }
