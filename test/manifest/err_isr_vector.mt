// mote: check --std ../../std --target attiny85
// With a device, every #[isr] names one of its vectors, once.
#[isr(TIMER0_OVF)]
fn tick() {}

// error@+1: vector 'TIMER0_OVF' already has a handler, 'tick'
#[isr(TIMER0_OVF)]
fn tock() {}

// error@+1: 'TIMER2_OVF' is not an interrupt vector of attiny85; VECTORS in hal.devices.attiny85 lists them
#[isr(TIMER2_OVF)]
fn other_part() {}

// error@+1: vector 'RESET' starts the program; it cannot have an #[isr] handler
#[isr(RESET)]
fn boot() {}
