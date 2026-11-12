// mote: check --programs
// An 'in' pin group is read, never driven.
program p {
    in sense: 1 pin
    loop {
        sense = 1 // error@+0: 'sense' is an 'in' pin group: the program reads it and cannot drive it
    }
}
