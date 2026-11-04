// mote: check
// What the front end cannot follow is refused in an ISR (docs/calls.md
// §2): a call through a function value, a method called through a trait
// bound, and a function named as a value that is not #[isr_safe].
trait Source {
    fn read(&self) -> u8
}

#[isr_safe]
fn through(f: fn() -> u8) -> u8 {
    // error@+1: ISR 'tick' calls through a function value, which cannot be checked for #[isr_safe] (tick -> through)
    f()
}

#[isr_safe]
fn bounded<S: Source>(s: &S) -> u8 {
    // error@+1: ISR 'tick' calls 'read' through the bound of 'S', which cannot be checked for #[isr_safe] (tick -> bounded)
    s.read()
}

struct Pin { v: u8 }
fn read(p: &Pin) -> u8 { p.v }
fn seven() -> u8 { 7 }

#[isr(TIMER0_OVF)]
fn tick() {
    // error@+1: ISR 'tick' uses 'seven', which is not #[isr_safe] (tick -> seven)
    let a = through(seven)
    let p = Pin { v: 1 }
    let b = bounded(&p)
}

fn main() -> never { loop {} }
