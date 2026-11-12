// mote: check
// asm { } is pioasm, PIO's own; the cpu engine has no raw form (docs/
// program.md §17.4).
program raw {
    out p: 1 pin
    asm { // error@+0: program 'raw': asm { } is pioasm, which only the PIO engine runs: give the program to it with [program.raw] engine = "pio" on a part whose CAPS.programs is "pio" (the RP2040, the RP2350); the cpu engine has no raw form
        set pins, 1 [3]
        set pins, 0
    }
}

fn main() -> never {
    let r = raw.load(p = PB0).start()
    loop {}
}
