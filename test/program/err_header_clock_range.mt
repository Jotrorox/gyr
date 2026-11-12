// mote: check --programs
// The clock is evaluated at compile time: 1 Hz to 2^32 - 1.
program p {
    clock 5000.mhz() // error@+0: a program's clock is 1 Hz to 4294967295 Hz
    loop { wait 1 }
}
