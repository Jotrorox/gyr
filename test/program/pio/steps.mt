// mote: check --programs --target rp2040
// lower.mt's `steps` loaded on GPIO2 and GPIO3, at clk_sys: one PIO cycle
// is one clk_sys cycle (8 ns), so test/sim/pio/timing.sh sees its edges
// on the cycles the cost model says (docs/program.md §15).
program steps {
    out a: 1 pin
    out b: 1 pin
    loop {
        a = 1
        wait 40
        b = 1
        wait 100
        a = 0
        b = 0
        wait 3
    }
}

fn main() -> never {
    let s = steps.load(a = GPIO2, b = GPIO3).start()
    loop {}
}
