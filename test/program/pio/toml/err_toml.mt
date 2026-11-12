// mote: check --target rp2040
// mote.toml's [program.NAME] tables: an engine the standard library does
// not have, a block that is not a number, a key that is neither engine
// nor block, and a table for a program the source does not have; each an
// error at mote.toml (docs/program.md §10.2).
program p {
    out a: 1 pin
    loop { a = 1; a = 0 }
}

program q {
    out a: 1 pin
    loop { a = 1; wait 1; a = 0 }
}

program r {
    out a: 1 pin
    loop { a = 1; wait 2; a = 0 }
}
