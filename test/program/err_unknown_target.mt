// mote: check --programs
// An assignment to a name the program does not have.
program p {
    out data: 1 pin
    loop {
        dta = 1 // error@+0: unknown name 'dta': not a pin group, a stream or a variable of program 'p'
    }
}
