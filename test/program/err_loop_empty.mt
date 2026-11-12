// mote: check --programs
// Every loop iteration takes a cycle.
program p {
    out data: 1 pin
    data = 1
    loop {} // error@+0: this loop has an empty body: every iteration must take a cycle
}
