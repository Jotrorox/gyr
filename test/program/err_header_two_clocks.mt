// mote: check
// One clock line.
program p {
    clock 8.mhz()
    clock 4.mhz() // error@+0: a program has one clock line
    loop { wait 1 }
}
