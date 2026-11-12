// mote: check --programs --target rp2040
// Counted loops, irq set, clear and wait, and waits written as durations
// at 2 MHz (500 ns a cycle). The inner loop: 1 + 4 × (1 + 1 + 1 + 2 + 1).
program pacer {
    clock 2.mhz()
    out led: 2 pins
    in btn: 1 pin
    loop {
        irq wait 0
        loop 4 {
            led = 0b01
            wait 500.ns()
            led = 0b10
            wait 1.us()
        }
        wait irq 1
        irq clear 1
        irq 2
        if btn {
            led = 0
        }
    }
}
