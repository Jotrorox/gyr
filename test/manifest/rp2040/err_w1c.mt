// mote: check --std ../../../std --target rp2040
// Write-1-to-clear on the RP2040 (docs/manifest.md §3, rule 4): its interrupt
// flags (TIMER_INTR), the armed alarms, the FIFO's error flags and the
// NVIC's clear-enable register; writing back what was read clears every
// flag that was set.
fn main() {
    // error@+1: cannot read-modify-write 'TIMER_INTR': writing back the value read clears every bit of it that is set (alarm_0, alarm_1, alarm_2 and alarm_3 are write-one-to-clear); assign only the fields to change
    TIMER_INTR |= 1
    // error@+1: cannot read-modify-write 'TIMER_ARMED': writing back the value read clears every bit of it that is set (armed is write-one-to-clear); assign only the fields to change
    TIMER_ARMED = TIMER_ARMED
    let st = SIO_FIFO_ST
    // error@+1: cannot read-modify-write 'SIO_FIFO_ST': writing back the value read clears every bit of it that is set (wof and roe are write-one-to-clear); assign only the fields to change
    SIO_FIFO_ST = st
    // error@+1: cannot read-modify-write 'NVIC_ICER.timer_irq_1': it is write-one-to-clear, so writing back the value read clears it whenever it is set; write 'NVIC_ICER.timer_irq_1 = 1' to clear it
    NVIC_ICER.timer_irq_1 = NVIC_ICER.timer_irq_1
}
