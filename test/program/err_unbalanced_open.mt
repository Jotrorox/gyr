// mote: check --programs
// In a balanced program a branch without an upper bound (a wait on a pin)
// cannot match the other, and a missing else counts as 0 cycles.
program p {
    balanced
    in sel: 1 pin
    in clk: 1 pin
    out data: 1 pin
    loop {
        if sel { // error@+0: unbalanced branches in balanced program 'p': the 'if' branch takes 2 or more cycles, and there is no 'else' branch (0 cycles)
            data = 1
            wait clk == 1
        }
    }
}
