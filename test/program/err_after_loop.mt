// mote: check --programs
// Nothing after a forever loop runs.
program p {
    out data: 1 pin
    loop {
        data = 1
    }
    data = 0 // error@+0: nothing after a loop without a count runs: it never ends
}
