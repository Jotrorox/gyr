// mote: check
// The clock is a Frequency.
program p {
    clock 125.ns() // error@+0: expected Frequency, found Duration
    loop { wait 1 }
}
