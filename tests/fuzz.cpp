// Differential test: the fast book and the reference book receive the same random order
// flow and must agree after every operation on the return value, the trades, and the top
// of the book. Full depth is compared at intervals and at the end.
//
//   fuzz <operations> <seed> [<seed> ...]
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "lob/book.hpp"
#include "lob/reference_book.hpp"

using namespace lob;

static bool run(std::uint64_t seed, int ops) {
    std::mt19937_64 rng(seed);
    Book fast(64);                        // small on purpose, so the pool and hash map have to grow
    ReferenceBook ref;
    std::vector<OrderId> live;            // ids that may be resting (some will already have traded)
    Trades tf, tr;
    OrderId next = 1;
    Price mid = 10'000;
    std::uint64_t trades = 0;
    auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<std::uint64_t>(n)); };

    for (int i = 0; i < ops; ++i) {
        tf.clear();
        tr.clear();
        bool a = false, b = false;
        int kind = pick(100);
        if (i % 5000 == 0) mid += pick(41) - 20;                    // let the market drift
        Side s = pick(2) ? Side::Buy : Side::Sell;
        Qty qty = static_cast<Qty>(1 + pick(200));
        if (kind < 45) {                                              // passive or aggressive limit order
            Price off = pick(30) - 6;                                 // sometimes crosses the spread
            Price px = s == Side::Buy ? mid - off : mid + off;
            auto tif = kind < 38 ? TimeInForce::GTC : kind < 42 ? TimeInForce::IOC : TimeInForce::FOK;
            OrderId id = next++;
            a = fast.add_limit(id, s, px, qty, tf, tif);
            b = ref.add_limit(id, s, px, qty, tr, tif);
            if (tif == TimeInForce::GTC) live.push_back(id);
        } else if (kind < 50) {                                       // market order
            OrderId id = next++;
            a = fast.add_market(id, s, qty, tf);
            b = ref.add_market(id, s, qty, tr);
        } else if (kind < 52 && !live.empty()) {                      // duplicate id
            OrderId id = live[static_cast<std::size_t>(pick(static_cast<int>(live.size())))];
            a = fast.add_limit(id, s, mid, qty, tf);
            b = ref.add_limit(id, s, mid, qty, tr);
        } else if (!live.empty()) {
            std::size_t at = static_cast<std::size_t>(pick(static_cast<int>(live.size())));
            OrderId id = live[at];
            if (kind < 85) {                                          // cancel
                a = fast.cancel(id);
                b = ref.cancel(id);
                live[at] = live.back();
                live.pop_back();
            } else if (kind < 93) {                                   // reduce
                a = fast.reduce(id, qty);
                b = ref.reduce(id, qty);
            } else {                                                  // replace
                Price px = s == Side::Buy ? mid - pick(20) + 3 : mid + pick(20) - 3;
                a = fast.replace(id, px, qty, tf);
                b = ref.replace(id, px, qty, tr);
            }
        }
        trades += tf.size();
        std::size_t n = (i % 1000 == 0 || i == ops - 1) ? 1'000'000 : 3;
        if (a != b || tf != tr || fast.size() != ref.size() || fast.depth(Side::Buy, n) != ref.depth(Side::Buy, n) ||
            fast.depth(Side::Sell, n) != ref.depth(Side::Sell, n)) {
            std::printf("seed %llu: books disagree at operation %d (kind %d)\n", static_cast<unsigned long long>(seed), i, kind);
            return false;
        }
    }
    std::printf("seed %llu: %d operations, %llu trades, %zu orders resting at the end, books identical\n",
                static_cast<unsigned long long>(seed), ops, static_cast<unsigned long long>(trades), fast.size());
    return true;
}

int main(int argc, char** argv) {
    int ops = argc > 1 ? std::atoi(argv[1]) : 300'000;
    bool ok = true;
    if (argc <= 2) ok = run(1, ops);
    for (int i = 2; i < argc; ++i) ok = run(std::strtoull(argv[i], nullptr, 10), ops) && ok;
    return ok ? 0 : 1;
}
