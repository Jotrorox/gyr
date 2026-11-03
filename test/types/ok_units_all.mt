// mote: check
// Every unit method.
fn f() {
    let a: Duration = 1.ns() + 2.us() + 3.ms() + 4.s() + 5.min() + 6.h()
    let b: Frequency = 1.hz() + 2.khz() + 3.mhz() + 9600.baud()
    let c: Voltage = 1.v() + 500.mv() + 1.8.v()
    let d: Cycles = 12.cycles()
}
