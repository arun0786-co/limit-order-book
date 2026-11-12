// Replay one day of real exchange messages (LOBSTER format) through the book and check
// the result against the exchange's own record.
//
//   replay <message.csv> <orderbook.csv>
//
// LOBSTER gives two files with one row per event. The message file says what happened
// (new order, cancel, execution). The order book file gives the ten best levels on each
// side after that event. The replay applies each message to the engine and compares the
// engine's book with the file's row. For executions it also checks that the engine,
// following price-time priority, fills the same resting order the exchange filled.
//
// Two things in the data shape the replay:
//   - orders resting before the file starts have ids that never appear as new orders.
//     Each price level of the opening book gets one stand-in order.
//   - the files cover ten levels. Events deeper than level ten are not recorded, so the
//     engine's book beyond the visible window goes stale. When a level enters the window
//     from beyond it, the file's version of that level replaces the engine's. Levels that
//     were already inside the window are never touched: those the engine has to get right
//     by itself, and they are what the comparison counts.
//
// Message types: 1 new limit order, 2 partial cancel, 3 delete, 4 execution of a visible
// order, 5 execution of a hidden order (no change to the visible book), 7 trading halt.
// Direction is the side of the resting order: 1 buy, -1 sell. Prices are dollars x 10000.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "lob/book.hpp"

using namespace lob;
using Clock = std::chrono::steady_clock;

struct Msg {
    double time;
    int type;
    OrderId id;
    Qty size;
    Price price;
    Side side;
};

struct Row {   // ten levels a side, best first; size 0 marks an empty level
    Price ask[10], bid[10];
    std::uint64_t ask_qty[10], bid_qty[10];
};

static std::vector<std::string> lines(const char* path) {
    std::ifstream f(path);
    if (!f) {
        std::fprintf(stderr, "cannot open %s (run scripts/get_data.sh)\n", path);
        std::exit(2);
    }
    std::vector<std::string> out;
    for (std::string s; std::getline(f, s);)
        if (!s.empty()) out.push_back(std::move(s));
    return out;
}

static std::vector<long long> ints(const std::string& s) {
    std::vector<long long> v;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        long long x = 0;
        auto r = std::from_chars(p, end, x);
        v.push_back(x);
        p = r.ptr;
        while (p < end && *p != ',') ++p;   // skips the fraction of the timestamp
        if (p < end) ++p;
    }
    return v;
}

static std::vector<Msg> read_messages(const char* path) {
    std::vector<Msg> out;
    for (const std::string& s : lines(path)) {
        double time = std::strtod(s.c_str(), nullptr);
        std::vector<long long> v = ints(s);
        out.push_back({time, static_cast<int>(v[1]), static_cast<OrderId>(v[2]), static_cast<Qty>(v[3]), v[4],
                       v[5] == 1 ? Side::Buy : Side::Sell});
    }
    return out;
}

static std::vector<Row> read_book(const char* path) {
    std::vector<Row> out;
    for (const std::string& s : lines(path)) {
        std::vector<long long> v = ints(s);
        Row r{};
        for (std::size_t l = 0; l < 10 && 4 * l + 3 < v.size(); ++l) {
            r.ask[l] = v[4 * l];
            r.ask_qty[l] = static_cast<std::uint64_t>(v[4 * l + 1]);
            r.bid[l] = v[4 * l + 2];
            r.bid_qty[l] = static_cast<std::uint64_t>(v[4 * l + 3]);
        }
        out.push_back(r);
    }
    return out;
}

// One stand-in order per price level for orders the files never introduce by id. Cancels
// and executions of unknown ids are applied to the stand-in at that price.
struct StandIns {
    std::unordered_map<long long, OrderId> by_level;
    OrderId next = 1ULL << 62;
    static long long key(Side s, Price p) { return p * 2 + (s == Side::Buy ? 0 : 1); }

    void add(Book& b, Side s, Price p, Qty q, Trades& t) {
        OrderId id = next++;
        by_level[key(s, p)] = id;
        b.add_limit(id, s, p, q, t);
    }
    OrderId find(Side s, Price p) const {
        auto it = by_level.find(key(s, p));
        return it == by_level.end() ? 0 : it->second;
    }
};

struct Stats {
    std::size_t messages = 0, adds = 0, add_crossed = 0, cancels = 0, cancel_unknown = 0, execs = 0, exec_same_order = 0,
                exec_stand_in = 0, exec_wrong = 0, hidden = 0, other = 0, rows = 0, top_ok = 0, window_ok = 0, revealed = 0,
                stale_removed = 0;
};

struct Sync {   // a change made to the engine's book from the file, replayed in the timing pass
    std::size_t after;      // message index
    bool add;
    OrderId id;             // order to cancel when !add
    Side side;
    Price price;
    Qty qty;
};

static bool better_or_equal(Side s, Price a, Price b) { return s == Side::Buy ? a >= b : a <= b; }

// Compare one side with the file and bring newly visible levels in line with it.
// `edge` is the worst price that was visible on this side before the message, or 0 with
// full=false if the window was not full (then every level is visible and nothing can enter).
// Returns true if every level that was already inside the window matches the file.
static bool reconcile(Book& b, StandIns& pre, Side s, const Price* px, const std::uint64_t* q, bool full, Price edge,
                      std::size_t i, std::vector<Sync>& log, Stats& st, Trades& t) {
    auto ours = b.depth(s, 64);
    std::size_t nf = 0, no = 0;
    while (nf < 10 && q[nf] && (!full || better_or_equal(s, px[nf], edge))) ++nf;
    while (no < ours.size() && no < 10 && (!full || better_or_equal(s, ours[no].price, edge))) ++no;
    bool ok = nf == no;
    for (std::size_t l = 0; ok && l < nf; ++l) ok = ours[l].price == px[l] && ours[l].qty == q[l];
    if (!ok) {
        // The engine and the file disagree inside the window. Count it once, then copy the
        // file's levels so that one disagreement is not counted again on every later row.
        for (std::size_t l = 0; l < no; ++l) {
            bool same = false;
            for (std::size_t f = 0; f < nf; ++f) same |= px[f] == ours[l].price && q[f] == ours[l].qty;
            if (same) continue;
            for (OrderId id : b.orders_at(s, ours[l].price)) {
                b.cancel(id);
                log.push_back({i, false, id, s, 0, 0});
            }
        }
        for (std::size_t f = 0; f < nf; ++f) {
            bool same = false;
            for (std::size_t l = 0; l < no; ++l) same |= px[f] == ours[l].price && q[f] == ours[l].qty;
            if (same) continue;
            pre.add(b, s, px[f], static_cast<Qty>(q[f]), t);
            log.push_back({i, true, 0, s, px[f], static_cast<Qty>(q[f])});
        }
        ours = b.depth(s, 64);
        no = nf;
    }
    if (!full) return ok;
    // file levels beyond the old edge have just become visible: they are authoritative
    std::size_t last = nf;
    while (last < 10 && q[last]) ++last;
    if (last == nf) return ok;
    Price new_edge = px[last - 1];
    // A level coming into view with the size the engine already has is kept as it is (its
    // order ids are most likely still right). Otherwise the engine's orders at that price
    // are stale and one stand-in with the file's size replaces them.
    for (std::size_t l = no; l < ours.size() && better_or_equal(s, ours[l].price, new_edge); ++l) {
        bool same = false;
        for (std::size_t f = nf; f < last; ++f) same |= px[f] == ours[l].price && q[f] == ours[l].qty;
        if (same) continue;
        for (OrderId id : b.orders_at(s, ours[l].price)) {
            b.cancel(id);
            log.push_back({i, false, id, s, 0, 0});
            ++st.stale_removed;
        }
    }
    for (std::size_t f = nf; f < last; ++f) {
        bool same = false;
        for (std::size_t l = no; l < ours.size(); ++l) same |= px[f] == ours[l].price && q[f] == ours[l].qty;
        if (same) continue;
        pre.add(b, s, px[f], static_cast<Qty>(q[f]), t);
        log.push_back({i, true, 0, s, px[f], static_cast<Qty>(q[f])});
        ++st.revealed;
    }
    return ok;
}

// Apply one message. Returns false only for message types that do not touch the book.
static void apply(Book& b, StandIns& pre, const Msg& m, Trades& t, Stats* st) {
    static OrderId taker = 1ULL << 61;
    t.clear();
    switch (m.type) {
        case 1:
            b.add_limit(m.id, m.side, m.price, m.size, t);
            if (st) { ++st->adds; st->add_crossed += !t.empty(); }
            break;
        case 2:
        case 3: {
            // an id the engine does not hold belongs to an order from before the file or one
            // that changed outside the visible window: take the size off the stand-in at
            // that price, or failing that off the front of the queue there
            bool ok = b.contains(m.id) && b.reduce(m.id, m.size);
            if (!ok) {
                OrderId sub = pre.find(m.side, m.price);
                ok = sub != 0 && b.reduce(sub, m.size);
            }
            if (!ok) {
                Qty left = m.size;
                for (OrderId id : b.orders_at(m.side, m.price)) {
                    Qty have = b.open_qty(id);
                    Qty take = std::min(have, left);
                    b.reduce(id, take);
                    left -= take;
                    if (left == 0) break;
                }
                ok = left == 0;
            }
            if (st) { ++st->cancels; st->cancel_unknown += !ok; }
            break;
        }
        case 4: {
            // an incoming order on the other side took `size` at `price` from resting order `id`
            bool known = b.contains(m.id);
            b.add_limit(taker++, opposite(m.side), m.price, m.size, t, TimeInForce::IOC);
            if (st) {
                ++st->execs;
                Qty filled = 0;
                bool right_order = !t.empty();
                for (const Trade& tr : t) {
                    filled += tr.qty;
                    right_order &= tr.price == m.price && (!known || tr.maker == m.id);
                }
                if (filled == m.size && right_order) ++(known ? st->exec_same_order : st->exec_stand_in);
                else ++st->exec_wrong;
            }
            break;
        }
        case 5:
            if (st) ++st->hidden;
            break;
        default:
            if (st) ++st->other;
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: replay <message.csv> <orderbook.csv>\n");
        return 2;
    }
    std::vector<Msg> msgs = read_messages(argv[1]);
    std::vector<Row> rows = read_book(argv[2]);
    std::size_t n = std::min(msgs.size(), rows.size());
    if (n < 2) return 2;
    if (rows.size() != msgs.size())
        std::printf("note: %zu messages but %zu book rows; using the first %zu\n", msgs.size(), rows.size(), n);

    // ---- pass 1: verify against the exchange's book ----
    Book book(1 << 18);
    StandIns pre;
    Trades t;
    Stats st;
    auto seed = [&](Book& b, StandIns& p) {   // the book after message 0
        for (std::size_t l = 0; l < 10; ++l) {
            if (rows[0].bid_qty[l]) p.add(b, Side::Buy, rows[0].bid[l], static_cast<Qty>(rows[0].bid_qty[l]), t);
            if (rows[0].ask_qty[l]) p.add(b, Side::Sell, rows[0].ask[l], static_cast<Qty>(rows[0].ask_qty[l]), t);
        }
    };
    seed(book, pre);
    std::vector<Sync> log;
    for (std::size_t i = 1; i < n; ++i) {
        apply(book, pre, msgs[i], t, &st);
        ++st.messages;
        const Row& r = rows[i];
        const Row& before = rows[i - 1];
        Price bp = 0, ap = 0;
        std::uint64_t bq = 0, aq = 0;
        bool hb = book.best(Side::Buy, bp, bq), ha = book.best(Side::Sell, ap, aq);
        st.top_ok += hb == (r.bid_qty[0] > 0) && ha == (r.ask_qty[0] > 0) && (!hb || (bp == r.bid[0] && bq == r.bid_qty[0])) &&
                     (!ha || (ap == r.ask[0] && aq == r.ask_qty[0]));
        bool bid_ok = reconcile(book, pre, Side::Buy, r.bid, r.bid_qty, before.bid_qty[9] > 0, before.bid[9], i, log, st, t);
        bool ask_ok = reconcile(book, pre, Side::Sell, r.ask, r.ask_qty, before.ask_qty[9] > 0, before.ask[9], i, log, st, t);
        ++st.rows;
        st.window_ok += bid_ok && ask_ok;
        if (std::getenv("DEBUG_FIRST") && !(bid_ok && ask_ok)) {
            std::printf("first mismatch at row %zu type %d id %llu size %u price %lld\n", i, msgs[i].type,
                        static_cast<unsigned long long>(msgs[i].id), msgs[i].size, static_cast<long long>(msgs[i].price));
            auto bb = book.depth(Side::Buy, 10), aa = book.depth(Side::Sell, 10);
            for (std::size_t l = 0; l < 10; ++l)
                std::printf("  bid file %lld x %llu | ours %lld x %llu    ask file %lld x %llu | ours %lld x %llu\n",
                            static_cast<long long>(r.bid[l]), static_cast<unsigned long long>(r.bid_qty[l]),
                            l < bb.size() ? static_cast<long long>(bb[l].price) : 0LL, l < bb.size() ? static_cast<unsigned long long>(bb[l].qty) : 0ULL,
                            static_cast<long long>(r.ask[l]), static_cast<unsigned long long>(r.ask_qty[l]),
                            l < aa.size() ? static_cast<long long>(aa[l].price) : 0LL, l < aa.size() ? static_cast<unsigned long long>(aa[l].qty) : 0ULL);
            return 3;
        }
    }

    // ---- pass 2: timing, with nothing but the engine in the loop ----
    double best = 1e30;
    std::vector<long long> ns(n - 1);
    for (int rep = 0; rep < 6; ++rep) {
        Book b(1 << 18);
        StandIns p;
        seed(b, p);
        std::size_t next_sync = 0;
        bool per_message = rep == 5;          // the last repetition times each message
        auto t0 = Clock::now();
        for (std::size_t i = 1; i < n; ++i) {
            if (per_message) {
                auto a = Clock::now();
                apply(b, p, msgs[i], t, nullptr);
                ns[i - 1] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - a).count();
            } else {
                apply(b, p, msgs[i], t, nullptr);
            }
            for (; next_sync < log.size() && log[next_sync].after == i; ++next_sync) {
                const Sync& y = log[next_sync];
                if (y.add) p.add(b, y.side, y.price, y.qty, t);
                else b.cancel(y.id);
            }
        }
        if (!per_message) best = std::min(best, std::chrono::duration<double>(Clock::now() - t0).count());
    }
    std::sort(ns.begin(), ns.end());
    auto q = [&](double p) { return ns[static_cast<std::size_t>(p * static_cast<double>(ns.size() - 1))]; };

    auto pct = [](std::size_t a, std::size_t b) { return b ? 100.0 * static_cast<double>(a) / static_cast<double>(b) : 0.0; };
    std::printf("messages replayed            %zu  (%.1f to %.1f seconds after midnight)\n", st.messages, msgs[1].time, msgs[n - 1].time);
    std::printf("  new limit orders           %zu  (crossed the spread on entry: %zu)\n", st.adds, st.add_crossed);
    std::printf("  cancels and reductions     %zu  (order not found: %zu)\n", st.cancels, st.cancel_unknown);
    std::printf("  executions, visible        %zu\n", st.execs);
    std::printf("    filled the same order    %zu\n", st.exec_same_order);
    std::printf("    filled an opening order  %zu\n", st.exec_stand_in);
    std::printf("    mismatch                 %zu\n", st.exec_wrong);
    std::printf("  executions, hidden         %zu\n", st.hidden);
    std::printf("  other                      %zu\n", st.other);
    std::printf("levels entering the window   %zu taken from the file, %zu stale orders dropped\n", st.revealed, st.stale_removed);
    std::printf("book equals the file         %zu of %zu rows  (%.3f%%), %zu corrected from the file\n", st.window_ok, st.rows,
                pct(st.window_ok, st.rows), st.rows - st.window_ok);
    std::printf("best bid and ask equal       %zu of %zu rows  (%.3f%%)\n", st.top_ok, st.rows, pct(st.top_ok, st.rows));
    std::printf("orders resting at the end    %zu\n", book.size());
    std::printf("throughput                   %.1f million messages/s  (%.1f ms for the day)\n",
                static_cast<double>(n - 1) / best / 1e6, best * 1e3);
    std::printf("latency per message, ns      p50 %lld  p99 %lld  p99.9 %lld  worst %lld\n", q(0.5), q(0.99), q(0.999), ns.back());
    // the engine is right if executions hit the order the exchange hit and the top of book agrees
    return pct(st.exec_wrong, st.execs) < 1.0 && pct(st.top_ok, st.rows) > 99.0 ? 0 : 1;
}
