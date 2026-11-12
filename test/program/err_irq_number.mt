// mote: check --programs
// irq numbers are 0 to 7.
program p {
    loop {
        irq set 8 // error@+0: expected an irq number from 0 to 7, found '8'
    }
}
