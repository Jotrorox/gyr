// mote: size --why led
// mote size --why (docs/passes.md §7): the shortest call chain from an
// entry point that keeps a function alive, with the call sites. `led` is
// reached from main through blink (and from show, one call later, which
// is not the shortest chain). The chain is the program's as written; pass
// inline then copies led into blink and blink into main (docs/passes.md
// §9), and the last line says so.
fn led(on: bool) -> bool { !on }

fn blink() {
    let a = led(true)
}

fn show() { blink() }

fn unused() { led(false) }

fn main() -> never {
    blink()
    loop { show() }
}
