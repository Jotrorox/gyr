// mote: check --std ../../std --host linux-aarch64
// A signal's handler is held to the ISR rules (docs/os.md §10,
// docs/calls.md §2): it calls only #[isr_safe] functions, and os.stdio's
// out, which loops over write(2) with what it has written so far, is not
// one; the program's handler sets a flag instead.
use os.stdio

#[isr(SIGINT)]
fn on_int() {
    // error@+1: ISR 'on_int' calls 'out', which is not #[isr_safe] (on_int -> out)
    stdio.out("interrupted\n")
}

fn main() {}
