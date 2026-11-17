// mote: ir --verify --target esp32c6
// core.lp.start() (docs/cores.md §11): the built-in core_load of the LP
// core's image, @core.lp.image, then the manifest's core_start; the LP
// core's program follows core 0's, an image of its own.
core lp {
    loop {}
}

fn main() -> never {
    core.lp.start()
    loop {}
}
