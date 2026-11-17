// mote: build --target esp32c6 -o /dev/null
// start() starts a core this one loads (docs/cores.md §11).
fn main() -> never {
    core.hp.start()   // error@+0: start() starts a core this one loads, core.NAME.start() with a core whose CORES section says loaded_by(…) (docs/cores.md §11)
    loop {}
}
