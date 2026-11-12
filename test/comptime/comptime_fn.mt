// mote: check --comptime
// #[comptime] (docs/comptime.md §7): a function only the interpreter runs.
// The IR never lowers it, so it may use what only comptime has (a
// capped array of structs built by push, recursion without a bound).
struct Step { at: u8, len: u8 }

#[comptime]
fn steps(n: u8) -> [Step; ..8] {
    var out: [Step; ..8] = []
    for i in 0..n {
        out.push(Step { at: i * 2, len: fib(i) })
    }
    out
}

#[comptime]
fn fib(n: u8) -> u8 {
    if n < 2 { n } else { fib(n - 1) + fib(n - 2) }
}

const STEPS: [Step; ..8] = steps(6)

fn main() {}
