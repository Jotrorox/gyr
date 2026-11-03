// mote: check
// Units are made by unit methods and passed as themselves.
const BLINK: Duration = 500.ms()
fn delay(d: Duration) {}
fn f() {
    delay(BLINK)
    delay(3.s())
    let clock: Frequency = 4.mhz()
    let vcc: Voltage = 3.3.v()
    let budget: Cycles = 40.cycles()
}
