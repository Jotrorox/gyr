// mote: ir --after mono --std ../../std --target rp2040 --verify
// On a part that reads flash with RAM's loads (docs/passes.md §3),
// pass_mono merges a function's instance for a flash argument into its
// all-ram one: lowering makes `sum` and `sum[flash]`, as on the AVR
// (test/ir/flash.mt), and after mono `sum` is left (`// merged:
// sum[flash]`), its load load.ram; the call with GREETING passes the
// flash reference as it is.
const GREETING: [u8; 5] = "hello"
static var buf: [u8; 5] = [1, 2, 3, 4, 5]
static var out: u32 = 0

fn sum(s: &[u8]) -> u32 {
    var t: u32 = 0
    for b in s { t = t +% b as u32 }
    t
}

fn main() {
    out = sum(&GREETING) +% sum(&buf)
}
