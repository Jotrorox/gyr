// mote: build --target esp32c6 -o /dev/null
// The LP core's program is compiled under tier 0 (docs/cores.md §11): no
// data stacks, so a growing array is refused.
core lp {   // error@+0: core lp's program is compiled under tier 0, which has no data stacks (datastacks), and it uses one (a growing array, docs/stacks.md): keep it to fixed sizes (docs/cores.md §11)
    var xs: [u32; >..<] = []
    var n: u32 = 0
    loop {
        xs.push(n)
        n +%= 1
        if n == 8 { xs.clear() }
    }
}

fn main() -> never {
    core.lp.start()
    loop {}
}
