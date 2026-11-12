// mote: check --target rp2040
// 33 instructions: a body the PIO engine refuses, naming the engine, the
// count and the 32 slots of a block (docs/program.md §12.4).
program big { // error@+0: program 'big' lowers to 33 instructions on the PIO engine: a PIO block has 32 instruction slots, shared by its 4 state machines
    out p: 1 pin
    loop {
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
    }
}
