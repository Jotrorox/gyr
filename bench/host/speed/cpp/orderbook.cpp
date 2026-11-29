// bench/host/speed/cpp/orderbook.cpp: the limit order book of
// bench/host/speed/orderbook.gyr as idiomatic C++ writes it, in the style of
// Goose's bench/cpp (the same xorshift64, the same events, the same lines):
// each side a std::map from the price to its level, a level a std::list of
// orders in time order, and a std::unordered_map from an order's id to the
// side, price and list iterator a cancel needs. Every resting order is a
// list node and a hash node of its own; an emptied level is erased from its
// map. C++20; bench/host/run.sh builds it with clang++ -O2 -DBENCH_N=N.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <list>
#include <map>
#include <unordered_map>

#ifndef BENCH_N
#define BENCH_N 20000000
#endif

static inline uint64_t xs_next(uint64_t x) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

enum Side { BUY = 0, SELL = 1 };

struct Order {
    uint64_t id;
    uint32_t qty;
};

using Level = std::list<Order>;

struct Loc {
    Side side;
    int price;
    Level::iterator it;
};

struct Book {
    std::map<int, Level, std::greater<int>> bids;   // best (highest) first
    std::map<int, Level> asks;                      // best (lowest) first
    std::unordered_map<uint64_t, Loc> index;
    uint64_t trades = 0, volume = 0, notional = 0;

    template <class Side_map>
    uint32_t match(Side_map &other, uint32_t q, bool crosses_up, int p) {
        auto lvl = other.begin();
        while (q > 0 && lvl != other.end() && (crosses_up ? lvl->first <= p : lvl->first >= p)) {
            Level &queue = lvl->second;
            Order &o = queue.front();
            uint32_t f = q < o.qty ? q : o.qty;
            trades += 1;
            volume += f;
            notional += (uint64_t)f * (uint64_t)lvl->first;
            q -= f;
            o.qty -= f;
            if (o.qty == 0) {
                index.erase(o.id);
                queue.pop_front();
                if (queue.empty())
                    lvl = other.erase(lvl);
            }
        }
        return q;
    }

    void place(uint64_t id, Side side, int price, uint32_t qty) {
        uint32_t q = side == BUY ? match(asks, qty, true, price) : match(bids, qty, false, price);
        if (q == 0)
            return;
        Level &queue = side == BUY ? bids[price] : asks[price];
        queue.push_back(Order { id, q });
        index.emplace(id, Loc { side, price, std::prev(queue.end()) });
    }

    void cancel(uint64_t id) {
        auto it = index.find(id);
        if (it == index.end())
            return;
        const Loc &loc = it->second;
        if (loc.side == BUY) {
            auto lvl = bids.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty())
                bids.erase(lvl);
        } else {
            auto lvl = asks.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty())
                asks.erase(lvl);
        }
        index.erase(it);
    }
};

int main() {
    Book book;
    uint64_t r = 0x9E3779B97F4A7C15ull;
    uint64_t mid = 512;
    uint64_t next_id = 0;
    for (long long e = 0; e < BENCH_N; e++) {
        r = xs_next(r);
        uint64_t m = r % 3;
        if (m == 0 && mid > 100)
            mid -= 1;
        else if (m == 1 && mid < 924)
            mid += 1;
        r = xs_next(r);
        if (r % 10 < 7) {
            Side side = (Side)((r >> 8) & 1);
            uint64_t off = (r >> 16) % 50;
            uint32_t qty = (uint32_t)(1 + (r >> 32) % 100);
            int price = (int)(side == BUY ? mid - 25 + off : mid + 25 - off);
            book.place(next_id++, side, price, qty);
        } else if (next_id > 0) {
            uint64_t window = next_id < 1000 ? next_id : 1000;
            book.cancel(next_id - 1 - (r >> 8) % window);
        }
    }
    uint64_t nb = 0, na = 0, qb = 0, qa = 0;
    for (auto &[price, queue] : book.bids)
        for (auto &o : queue) {
            nb += 1;
            qb += o.qty;
        }
    for (auto &[price, queue] : book.asks)
        for (auto &o : queue) {
            na += 1;
            qa += o.qty;
        }
    printf("%llu\n", (unsigned long long)next_id);
    printf("%llu\n", (unsigned long long)book.trades);
    printf("%llu\n", (unsigned long long)book.volume);
    printf("%llu\n", (unsigned long long)book.notional);
    printf("%llu\n%llu\n%llu\n%llu\n", (unsigned long long)nb, (unsigned long long)qb,
           (unsigned long long)na, (unsigned long long)qa);
    printf("%lld\n", book.bids.empty() ? -1LL : (long long)book.bids.begin()->first);
    printf("%lld\n", book.asks.empty() ? -1LL : (long long)book.asks.begin()->first);
    return 0;
}
