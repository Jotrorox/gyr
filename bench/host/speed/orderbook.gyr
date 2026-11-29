// orderbook: a limit order book in the style of Goose's benchmarks (one
// file, its size on a BENCH_N line, its input from xorshift64, checksum
// lines on stdout, timed as a whole process). N events: seven in ten a
// limit order (a side, a price within 25 ticks of a mid price that walks a
// tick at a time, a quantity of 1 to 100) matched against the other side
// by price, then time, priority, its rest left on the book; the others a
// cancel of one of the last thousand orders (nothing when it has gone).
// Prints the trades, their volume and notional, and what rests on each
// side. cpp/orderbook.cpp is the same book as idiomatic C++ would write it
// (std::map of price levels, each a std::list of orders, and a
// std::unordered_map from an order's id to its place), with the same
// events and the same lines (bench/host/run.sh, bench/host/results.md).
//
// Here the layout is flat: every order ever placed is an element of one
// growing array, its id its index; a price level is the head and tail of a
// doubly linked FIFO through the orders, and the levels of each side are a
// fixed array indexed by the price, the best price kept and, when its level
// empties, found by a scan to the next level that is not empty (which is
// std::map's next entry). Nothing is allocated per order: the array grows
// on the data stack and goes when main returns.
use os.stdio
use std.fmt

const N: u32 = 20000000 // BENCH_N
const PRICES: usize = 1024
const NONE: u32 = 0xffffffff
const BUY: u8 = 0
const SELL: u8 = 1

struct Order { qty: u32, prev: u32, next: u32, price: u16, side: u8, live: bool }

struct Level { head: u32, tail: u32 }

struct Book {
    bids: [Level; PRICES],
    asks: [Level; PRICES],
    best_bid: i32,  // -1: no bid
    best_ask: i32,  // PRICES: no ask
    trades: u64,
    volume: u64,
    notional: u64,
}

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn print_u64(v: u64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

// Order id at the tail of its price's level.
fn rest(book: &mut Book, orders: &mut [Order; >..], id: u32) {
    let p = orders[id].price as usize
    let lv = if orders[id].side == BUY { &mut book.bids[p] } else { &mut book.asks[p] }
    orders[id].prev = lv.tail
    orders[id].next = NONE
    if lv.tail == NONE { lv.head = id } else { orders[lv.tail].next = id }
    lv.tail = id
    if orders[id].side == BUY {
        if p as i32 > book.best_bid { book.best_bid = p as i32 }
    } else if (p as i32) < book.best_ask {
        book.best_ask = p as i32
    }
}

// Order id out of its level; the best price moves on when its level empties.
fn unlink(book: &mut Book, orders: &mut [Order; >..], id: u32) {
    let p = orders[id].price as usize
    let side = orders[id].side
    let prev = orders[id].prev
    let next = orders[id].next
    orders[id].live = false
    let lv = if side == BUY { &mut book.bids[p] } else { &mut book.asks[p] }
    if prev == NONE { lv.head = next } else { orders[prev].next = next }
    if next == NONE { lv.tail = prev } else { orders[next].prev = prev }
    if lv.head != NONE { return }
    if side == BUY {
        if p as i32 == book.best_bid {
            var b = book.best_bid - 1
            while b >= 0 && book.bids[b as usize].head == NONE { b -= 1 }
            book.best_bid = b
        }
    } else if p as i32 == book.best_ask {
        var a = book.best_ask + 1
        while a < PRICES as i32 && book.asks[a as usize].head == NONE { a += 1 }
        book.best_ask = a
    }
}

// A new limit order: matched while it crosses, its rest left on the book.
fn place(book: &mut Book, orders: &mut [Order; >..], side: u8, price: u16, qty: u32) {
    var q = qty
    let p = price as i32
    loop {
        if q == 0 { break }
        var best: i32 = 0
        if side == BUY {
            if book.best_ask > p || book.best_ask == PRICES as i32 { break }
            best = book.best_ask
        } else {
            if book.best_bid < p || book.best_bid < 0 { break }
            best = book.best_bid
        }
        let o = if side == BUY { book.asks[best as usize].head } else { book.bids[best as usize].head }
        let f = if q < orders[o].qty { q } else { orders[o].qty }
        book.trades += 1
        book.volume += f as u64
        book.notional += f as u64 * best as u64
        q -= f
        orders[o].qty -= f
        if orders[o].qty == 0 { unlink(book, orders, o) }
    }
    orders.push(Order { qty: q, prev: NONE, next: NONE, price: price, side: side, live: q > 0 })
    if q > 0 { rest(book, orders, (orders.len() - 1) as u32) }
}

fn main() {
    var orders: [Order; >..] = []
    var book = Book {
        bids: [Level { head: NONE, tail: NONE }; PRICES],
        asks: [Level { head: NONE, tail: NONE }; PRICES],
        best_bid: -1,
        best_ask: PRICES as i32,
        trades: 0,
        volume: 0,
        notional: 0,
    }
    var r: u64 = 0x9E3779B97F4A7C15
    var mid: u64 = 512
    for _ in 0..N {
        r = xs_next(r)
        let m = r % 3
        if m == 0 && mid > 100 {
            mid -= 1
        } else if m == 1 && mid < 924 {
            mid += 1
        }
        r = xs_next(r)
        if r % 10 < 7 {
            let side = ((r >> 8) & 1) as u8
            let off = (r >> 16) % 50
            let qty = (1 + (r >> 32) % 100) as u32
            let price = if side == BUY { mid - 25 + off } else { mid + 25 - off }
            place(&mut book, &mut orders, side, price as u16, qty)
        } else if orders.len() > 0 {
            let n = orders.len() as u64
            let window = if n < 1000 { n } else { 1000 }
            let id = (n - 1 - (r >> 8) % window) as u32
            if orders[id].live { unlink(&mut book, &mut orders, id) }
        }
    }
    var nb: u64 = 0
    var na: u64 = 0
    var qb: u64 = 0
    var qa: u64 = 0
    for o in &orders {
        if o.live {
            if o.side == BUY {
                nb += 1
                qb += o.qty as u64
            } else {
                na += 1
                qa += o.qty as u64
            }
        }
    }
    print_u64(orders.len() as u64)
    print_u64(book.trades)
    print_u64(book.volume)
    print_u64(book.notional)
    print_u64(nb)
    print_u64(qb)
    print_u64(na)
    print_u64(qa)
    print_i64(book.best_bid as i64)
    print_i64(if book.best_ask == PRICES as i32 { -1 } else { book.best_ask as i64 })
}
