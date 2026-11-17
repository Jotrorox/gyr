// mote: build --target esp32c6 -o /dev/null
// The LP core does not start itself: its loader's program does (docs/cores.md §11).
core lp {
    core.lp.start()   // error@+0: core lp is loaded by core hp: core.lp.start() belongs in that core's program
    loop {}
}

fn main() -> never {
    loop {}
}
