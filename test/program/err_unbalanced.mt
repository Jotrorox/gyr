// mote: check --programs
// A balanced program whose two branches differ: refused at the if, with
// both counts.
program p {
    clock 8.mhz()
    balanced
    in sel: 1 pin
    out data: 1 pin
    loop {
        if sel { // error@+0: unbalanced branches in balanced program 'p': the 'if' branch takes 3 cycles, the 'else' branch 2 cycles
            data = 1
            wait 2
        } else {
            data = 0
            wait 1
        }
    }
}
