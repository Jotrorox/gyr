// mote: check --programs
// A program block: the session program.lsp breaks its body, whose error
// must show at the body's own line and column, then fixes it.
program blink {
    clock 1.mhz()
    out led: 1 pin
    loop {
        led = 1
        wait 2
        led = 0
        wait 2
    }
}
