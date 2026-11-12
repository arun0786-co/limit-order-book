// Throughput and latency on synthetic order flow, fast book against the reference book.
//
//   bench [operations] [seed]
//
// The flow is generated up front, so the timed loop contains only book operations. Mix:
// 48% new passive limit orders, 2% aggressive limit orders, 3% market orders, 44%
// cancels, 3% reductions. Throughput is timed over the whole run; latency is timed per
// operation in a second pass, and includes about 20 ns of clock overhead.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <type_traits>
#include <vector>

#include "lob/book.hpp"
#include "lob/reference_book.hpp"

using namespace lob;
using Clock = std::chrono::steady_clock;

struct Op {
    enum Kind : std::uint8_t { Limit, Market, Cancel, Reduce } kind;
    Side side;
    Qty qty;
    OrderId id;
    Price price;
};

static std::vector<Op> generate(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<Op> ops;
    ops.reserve(n);
    std::vector<OrderId> live;
    OrderId next = 1;
    Price mid = 100'000;
    std::geometric_distribution<int> depth(0.15);     // most orders land near the best price
    auto pick = [&](std::size_t k) { return static_cast<std::size_t>(rng() % k); };
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 2000 == 0) mid += static_cast<Price>(pick(21)) - 10;
        Side s = pick(2) ? Side::Buy : Side::Sell;
        Qty qty = static_cast<Qty>(1 + pick(500));
        std::size_t r = pick(100);
        if (r < 50 || live.empty()) {
            Price off = r < 2 ? -3 : 1 + depth(rng);  // r < 2: crosses the spread
            ops.push_back({Op::Limit, s, qty, next, s == Side::Buy ? mid - off : mid + off});
            live.push_back(next++);
        } else if (r < 53) {
            ops.push_back({Op::Market, s, qty, next++, 0});
        } else {
            std::size_t at = pick(live.size());
            if (r < 97) {
                ops.push_back({Op::Cancel, s, 0, live[at], 0});
                live[at] = live.back();
                live.pop_back();
            } else {
                ops.push_back({Op::Reduce, s, static_cast<Qty>(1 + pick(50)), live[at], 0});
            }
        }
    }
    return ops;
}

template <class B>
static inline void apply(B& b, const Op& op, Trades& t) {
    switch (op.kind) {
        case Op::Limit: b.add_limit(op.id, op.side, op.price, op.qty, t); break;
        case Op::Market: b.add_market(op.id, op.side, op.qty, t); break;
        case Op::Cancel: b.cancel(op.id); break;
        case Op::Reduce: b.reduce(op.id, op.qty); break;
    }
}

struct Result {
    double mops;
    std::uint64_t trades;
    std::size_t resting;
    long long p50, p99, p999, worst;
};

// The fast book is sized up front, as a production engine would be: growing the order pool
// or rehashing the id map in the middle of trading is where its worst-case latency comes from.
template <class B>
static B make() {
    if constexpr (std::is_constructible_v<B, std::size_t>) return B(1 << 20);
    else return B();
}

template <class B>
static Result measure(const std::vector<Op>& ops) {
    Result r{};
    double best = 1e30;
    for (int rep = 0; rep < 5; ++rep) {               // best of five for throughput
        B b = make<B>();
        Trades t;
        t.reserve(4096);
        std::uint64_t trades = 0;
        auto t0 = Clock::now();
        for (const Op& op : ops) {
            t.clear();
            apply(b, op, t);
            trades += t.size();
        }
        double sec = std::chrono::duration<double>(Clock::now() - t0).count();
        best = std::min(best, sec);
        r.trades = trades;
        r.resting = b.size();
    }
    r.mops = static_cast<double>(ops.size()) / best / 1e6;

    B b = make<B>();
    Trades t;
    t.reserve(4096);
    std::vector<long long> ns(ops.size());
    for (std::size_t i = 0; i < ops.size(); ++i) {
        t.clear();
        auto t0 = Clock::now();
        apply(b, ops[i], t);
        ns[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
    }
    std::sort(ns.begin(), ns.end());
    auto q = [&](double p) { return ns[static_cast<std::size_t>(p * static_cast<double>(ns.size() - 1))]; };
    r.p50 = q(0.50);
    r.p99 = q(0.99);
    r.p999 = q(0.999);
    r.worst = ns.back();
    return r;
}

int main(int argc, char** argv) {
    std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 5'000'000;
    std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 42;
    std::vector<Op> ops = generate(n, seed);
    Result f = measure<Book>(ops), r = measure<ReferenceBook>(ops);
    if (f.trades != r.trades || f.resting != r.resting) {
        std::printf("books disagree: %llu vs %llu trades\n", static_cast<unsigned long long>(f.trades),
                    static_cast<unsigned long long>(r.trades));
        return 1;
    }
    std::printf("%zu operations, %llu trades, %zu orders resting at the end\n\n", n, static_cast<unsigned long long>(f.trades), f.resting);
    std::printf("| book | million ops/s | p50 ns | p99 ns | p99.9 ns | worst ns |\n|---|---|---|---|---|---|\n");
    std::printf("| fast (sorted level vector, pooled orders) | %.1f | %lld | %lld | %lld | %lld |\n", f.mops, f.p50, f.p99, f.p999, f.worst);
    std::printf("| reference (std::map, std::list) | %.1f | %lld | %lld | %lld | %lld |\n", r.mops, r.p50, r.p99, r.p999, r.worst);
    std::printf("\nspeed-up %.1fx\n", f.mops / r.mops);
    return 0;
}
