// mote: check
// Critical<T> (docs/exec.md §12): made with Critical.new(v) in a static's
// initialiser, read with get() and written with set(v), each with
// interrupts masked; an ISR may touch it, `static var` or not.
static last: Critical<u32> = Critical.new(0)
static var level: Critical<u16> = Critical.new(500)

#[isr(TIMER0_OVF)]
fn tick() {
    last.set(last.get() +% 1)
    level.set(0)
}

fn main() -> never {
    loop {
        let t: u32 = last.get()
        if t > 1000 { level.set(level.get() +% 1) }
    }
}
