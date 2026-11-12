// mote: check
// A chain inside an ISR (docs/calls.md §5): the ISR calls the target, so
// the return never crosses it; the members are #[isr_safe] like anything
// an ISR runs (§2).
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
    Ok(step(step(x)))
}

#[isr(INT0)]
fn edge() {
    let r = run(1)
}

fn main() -> never {
    loop {}
}
