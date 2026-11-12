// mote: check --programs --target rp2040
// An if on the PIO, path by path (docs/program.md §11.4): `if sel` is
// `jmp pin` to the then branch (taken when sel is high), the else branch
// falls through and jumps past the then branch, which pays the same join
// cycle as a delay. The cost model says 2 + branch: with sel high, o is
// high 1 + (2 + 3) = 6 cycles of a 16-cycle pass; with sel low it falls
// in the else branch, 2 cycles after it rose, and the pass is 1 + (2 + 6)
// + 1 + 9 = 19. test/sim/pio/timing.sh measures both at clk_sys.
program branch {
    in sel: 1 pin
    out o: 1 pin
    loop {
        o = 1
        if sel {
            wait 3
        } else {
            o = 0
            wait 5
        }
        o = 0
        wait 9
    }
}

fn main() -> never {
    let b = branch.load(sel = GPIO4, o = GPIO5).start()
    loop {}
}
