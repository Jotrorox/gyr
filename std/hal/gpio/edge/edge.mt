// pin.edge on the micro executor (docs/exec.md §5): PCINT0's handler
// records a change of a pin enabled in the pin change mask in the
// executor's event byte, and the waiting task sees it in the next round.
// This module binds PCINT0 only when a program uses it (docs/passes.md
// §2): through pin.edge, which calls wanted().

#[isr(PCINT0)]
fn changed() { GPIOR1.b1 = 1 }

// A wait on a pin change: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
