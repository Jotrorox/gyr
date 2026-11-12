// mote: check --programs --target rp2040
// A quadrature decoder: on each rising edge of A, B says the direction.
// The program is balanced, so both branches must take the same time (2
// cycles each); the waits on a pin have no upper bound.
program quad {
    clock 10.mhz()
    balanced
    in a: 1 pin
    in b: 1 pin
    out steps: u8 shift left 8
    loop {
        wait a == 1
        if b == 1 {
            steps.push(1, 1)
            wait 1
        } else {
            steps.push(0, 1)
            wait 1.cycles()
        }
        wait !a
    }
}
