// sum: the control. Build a flat array of N i32 from the xorshift64
// generator, then scan it eight times, each pass folding its index into
// every element. Ports Goose's sum.goose at commit 1838de45: the array is
// a growing array on a data stack, as Goose's grow-only array is; nothing
// else differs.
use os.stdio
use std.fmt

const N: u32 = 128000000 // BENCH_N
const PASSES: i32 = 8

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
    var data: [i32; >..] = []
    var r: u64 = 12345
    for i in 0..N {
        r = xs_next(r)
        data.push(xs_mod(r, 1000) as i32)
    }
    var total: i64 = 0
    for p in 0..PASSES {
        for x in data { total += (x ^ p) as i64 }
    }
    print_i64(data.len() as i64)
    print_i64(total)
}
