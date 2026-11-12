// mote: check --programs
// A wait takes cycles or a duration; a frequency is refused, naming it.
program p {
    clock 8.mhz()
    out data: 1 pin
    loop {
        data = 1
        wait 4.mhz() // error@+0: a wait takes cycles or a duration, not a frequency: '4.mhz()'
    }
}
