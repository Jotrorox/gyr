// mote: check --programs
// 100 ns at 8 MHz is 0.8 of a 125 ns cycle: refused, with the fraction.
program p {
    clock 8.mhz()
    out data: 1 pin
    loop {
        data = 1
        wait 100.ns() // error@+0: 100 ns is not a whole number of cycles at the program's clock of 8000000 Hz (0.80 cycles)
    }
}
