// mote: check --programs
// A statement the sequence grammar does not have: the error is at the
// body's own line and column, not in std/program.
program p {
    out data: 1 pin
    loop {
        data = 1
        jump 3 // error@+0: unknown statement 'jump': a program body has let, loop, if, wait, irq, assignments and pushes
    }
}
