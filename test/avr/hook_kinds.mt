// mote: build --target attiny85 --asm --debug
// The kinds of regions in the write hook's side table (docs/avr.md §9),
// printed after the listing by --debug: below the stack of main and of
// what it calls; below the lowest stack an ISR can run on (it interrupts
// main at main's deepest at most); the tail of `stack` beyond its length
// after each push and pop (a `tail`: the simulator reads the length when
// a store happens); and a slot of main (`buf`) after its last use. The
// three hook_kinds_*.run.sim scripts run it with deliberately wrong
// tables and show the hook firing on each kind.
static var stack: [u8; ..4] = []
static var seen: u8 = 0
static var ticks: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() { ticks.add(1) }

fn poke(b: &mut [u8; 3], k: u8) {
    b[1] = k
    b[2] = b[0] +% k
}

fn main() -> never {
    TIMSK.toie0 = 1
    TCCR0B.cs0 = 1
    stack.push(5)
    stack.push(6)
    seen = stack.pop().unwrap_or(0)
    var buf: [u8; 3] = [1, 2, 3]
    poke(&mut buf, seen)
    poke(&mut buf, 9)
    seen = seen +% buf[2]
    loop {
        if ticks.load() > 3 { seen = 0 }
    }
}
