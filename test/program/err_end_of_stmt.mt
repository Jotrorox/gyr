// mote: check --programs
// One statement a line, or ';' between them.
program p {
    out data: 1 pin
    loop {
        data = 1 wait 2 // error@+0: expected the end of the statement, found 'wait'
    }
}
