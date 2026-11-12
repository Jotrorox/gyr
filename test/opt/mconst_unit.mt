// mote: ir --after mconst
// A unit of a constant is a constant (docs/passes.md §4): in `wait`,
// whose every call passes 10 000, `(n / 2).ns()` folds to the Duration, so
// the delay it waits is an immediate (an exact counted loop, docs/avr.md
// §6.8), as a literal's `4700.ns()` is; `us` scales by 1000.
static var OUT: u8 = 0

fn wait(n: u64) {
    (n / 2).ns().spin()
    OUT = OUT +% 1
    (n as u32).us().spin()
}

fn main() -> never {
    wait(10_000)
    wait(10_000)
    loop {}
}
