// mote: check
// doc.pdf: the chain "may not cross … an ISR" (docs/calls.md §5): an
// interrupt has no caller its return could reach, so an ISR on the chain
// is refused at its name, with the path to the return. An ISR that calls
// the target itself is fine: the chain lies inside it.
enum E { Zero }

#[isr_safe]
fn step(x: u8) -> u8 {
    if x == 0 {
        return E.Zero from run
    }
    x - 1
}

#[isr_safe]
fn run(x: u8) -> Result<u8, E> {
    Ok(step(x))
}

// error@+2: 'return ... from run' cannot cross the ISR 'edge' (edge -> step): an interrupt returns into whatever it interrupted
#[isr(INT0)]
fn edge() {
    let s = step(1)
}

#[isr(PCINT0)]
fn changed() {
    let r = run(1)
}

fn main() -> never {
    loop {}
}
