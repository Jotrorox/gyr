// mote: check --programs
// A quantity in a body is read with the language's unit table: one that
// is not a whole number of its base unit, or too large, is refused there.
program p {
    clock 8.mhz()
    wait 0.5.ns() // error@+0: this quantity is not a whole number of its base unit, or too large
}
