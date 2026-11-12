// mote: check --programs
// The largest a quantity can be is i64's range in its base unit.
program p {
    clock 8.mhz()
    wait 9223372039.s() // error@+0: this quantity is not a whole number of its base unit, or too large
}
