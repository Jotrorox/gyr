// mote: check --programs
// A variable is declared once; a name of the header cannot be one.
program p {
    out data: 1 pin
    let b = 1
    let data = 2 // error@+0: 'data' names a pin group or stream of program 'p'
    loop { data = b }
}
