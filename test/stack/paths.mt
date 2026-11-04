// mote: stack --target attiny85
// mote stack (docs/stack.md §3): the deepest path from main goes through
// a call with five bytes of stack arguments (`wide`'s e and f, below r8:
// docs/avr.md §5) and the multiply helper; the ISR on Timer0's overflow
// calls a function, so its prologue saves every call-used register, and
// one interrupt frame lands on top of main's deepest point.
// paths.run.sim runs it until an interrupt has landed there: the
// watermark equals the bound.
static var acc: u16 = 7
static hits: Atomic<u8> = Atomic.new(0)

fn leaf(a: u16, b: u16) -> u16 { a *% b }

fn wide(a: u32, b: u32, c: u32, d: u32, e: u32, f: u8) -> u16 {
    leaf(a as u16 +% e as u16, b as u16 +% f as u16) +% c as u16 +% d as u16
}

#[isr_safe]
fn bump(x: u8) -> u8 { x +% 1 }

#[isr(TIMER0_OVF)]
fn tick() { hits.store(bump(hits.load())) }

fn main() -> never {
    TCCR0B.cs0 = 1        // clk/1: an overflow every 256 cycles
    TIMSK.toie0 = 1
    loop {
        acc = wide(1, 2, 3, 4, acc as u32, hits.load())
    }
}
