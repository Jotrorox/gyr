// mote: check --programs
// MAX_STMTS: 256 statements in one body.
program p {
    out data: 1 pin
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    data = 1; data = 0; data = 1; data = 0; data = 1; data = 0; data = 1; data = 0
    wait 1 // error@+0: this program body has more than MAX_STMTS = 256 statements
}
