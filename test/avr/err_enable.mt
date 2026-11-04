// mote: build --target attiny85 --asm
// A store that may set the enable field of a vector the program does not
// bind is an error (docs/avr.md §4, the manifest's ENABLES): that
// interrupt would run into an unused vector. A field write (TIMSK.toie0,
// which is in/ori/out; ACSR.acie, which is sbi), a whole-register write
// of a constant whose bits include the field (GIMSK = 0x40 sets int0),
// and a field write of a value computed at run time are each refused,
// naming the vector. Clearing an enable, or setting one of a bound
// vector (PCINT0), is fine.
static var on: u8 = 1

#[isr(PCINT0)]
fn changed() {}

fn main() -> never {
    // error@+1: this write may enable the TIMER0_OVF interrupt (TIMSK.toie0), but the program binds no #[isr(TIMER0_OVF)], so it would run into vector 5, which has no handler; bind one with #[isr(TIMER0_OVF)] fn …, or leave TIMSK.toie0 0
    TIMSK.toie0 = 1
    // error@+1: this write may enable the ANA_COMP interrupt (ACSR.acie), but the program binds no #[isr(ANA_COMP)], so it would run into vector 7, which has no handler; bind one with #[isr(ANA_COMP)] fn …, or leave ACSR.acie 0
    ACSR.acie = 1
    // error@+1: this write may enable the INT0 interrupt (GIMSK.int0), but the program binds no #[isr(INT0)], so it would run into vector 1, which has no handler; bind one with #[isr(INT0)] fn …, or leave GIMSK.int0 0
    GIMSK = 0x40
    // error@+1: this write may enable the WDT interrupt (WDTCR.wdie), but the program binds no #[isr(WDT)], so it would run into vector 12, which has no handler; bind one with #[isr(WDT)] fn …, or leave WDTCR.wdie 0
    WDTCR.wdie = on
    GIMSK = 0x20
    TIMSK = 0
    TIMSK.toie1 = 0
    loop {}
}
