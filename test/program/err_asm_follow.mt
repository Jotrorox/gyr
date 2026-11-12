// mote: check --programs
// An asm block is the whole body.
program p {
    out data: 1 pin
    asm {
        set pins, 1
    }
    data = 1 // error@+0: an asm block is a program's whole body: nothing may follow it
}
