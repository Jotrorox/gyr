// push: push N records while keeping a reference to every 64th one, then
// sum the records and the marked records' values. Ports Goose's
// push.goose at commit 1838de45.
//
// A growing array lives on a data stack, so a push never moves memory and
// a reference taken into the array stays valid across all later growth,
// as in Goose. Mote's push gives (), not a reference to the new element,
// so the mark is taken as &items[i] right after the push.
use os.stdio
use std.fmt

const N: u32 = 64000000 // BENCH_N

struct Item { key: i32, val: i32 }

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: i64) -> i64 { (x % (k as u64)) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn main() {
    var items: [Item; >..] = []
    var marks: [&Item; >..] = []
    var r: u64 = 12345
    for i in 0..N {
        r = xs_next(r)
        items.push(Item { key: xs_mod(r, 1000000) as i32, val: (i % 97) as i32 })
        if i % 64 == 0 { marks.push(&items[i]) } // A reference, kept across all later growth.
    }
    var total: i64 = 0
    for it in items { total += it.key as i64 }
    var mt: i64 = 0
    for m in marks { mt += m.val as i64 }
    print_i64(items.len() as i64)
    print_i64(marks.len() as i64)
    print_i64(total)
    print_i64(mt)
}
