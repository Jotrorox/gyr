// mote: check --programs
// A name that is no pin group, stream or variable of the program.
program p {
    out data: 1 pin
    loop {
        data = levle // error@+0: unknown name 'levle': not a pin group, a stream or a variable of program 'p'
    }
}
