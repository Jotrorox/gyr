// mote: check --target rp2040
// mote.toml's [program.NAME] engine longer than an engine's name may be:
// one error at mote.toml naming the length, and the value never cut short
// to a name (docs/program.md §10.2).
// error@3: [program.p] engine 'pio_pio_pio_pio_pio' is longer than 15 bytes
program p {
    out a: 1 pin
    loop { a = 1; a = 0 }
}
