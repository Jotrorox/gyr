// mote: build --target esp32c6 -o /dev/null
// No core lp block, no image to start (docs/cores.md §11).
fn main() -> never {
    core.lp.start()   // error@+0: core.lp.start(): the program has no core lp { … } block, so there is no image to start
    loop {}
}
