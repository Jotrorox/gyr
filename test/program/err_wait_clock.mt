// mote: check --programs
// A wait written as a duration needs the program's clock.
program p {
    out data: 1 pin
    loop {
        data = 1
        wait 375.ns() // error@+0: wait 375.ns() needs the program's clock: add a line 'clock 8.mhz()' to program 'p'
    }
}
