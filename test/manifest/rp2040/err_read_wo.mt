// mote: check --std ../../../std --target rp2040
// Reading what the RP2040 makes write-only: the SIO's set, clear and xor
// registers, the TIMER's write latches, the FIFO's write port.
fn main() {
    // error@+1: cannot read 'SIO_GPIO_OUT_SET': the register is write-only
    let a = SIO_GPIO_OUT_SET
    // error@+1: cannot read 'TIMER_TIMEHW': the register is write-only
    let b = TIMER_TIMEHW
    // error@+1: cannot read 'SIO_FIFO_WR': the register is write-only
    let c = SIO_FIFO_WR
    // error@+1: cannot read 'SIO_GPIO_OE_CLR': the register is write-only
    SIO_GPIO_OE_CLR |= 1
}
