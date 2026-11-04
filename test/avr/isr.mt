// mote: build --target attiny85 --asm
// An ISR on Timer0's overflow (docs/avr.md §5, §6.5): its prologue saves
// r1, r0 and SREG and every register it writes, and since it calls a
// function, every call-used register; isr_exit restores them and ends
// with reti. The startup enables interrupts because the program binds a
// vector. Main keeps values in registers across a busy loop and checks
// them, so a register the ISR failed to restore shows up in `bad`; it
// reads the 16-bit counter with atomic_load (cli, two bytes, SREG back).
static ticks: Atomic<u16> = Atomic.new(0)
static var seen: u16 = 0
static var bad: u8 = 0

#[isr_safe]
fn bump(t: u16) -> u16 { t +% 3 }

#[isr(TIMER0_OVF)]
fn tick() {
    let t = ticks.load()
    ticks.store(bump(t) -% 2)
}

fn main() -> never {
    TCCR0B.cs0 = 2        // clk/8: an overflow every 2048 cycles
    TIMSK.toie0 = 1
    var a: u8 = 1
    var b: u16 = 1000
    var c: u32 = 100000
    loop {
        a = a +% 1
        b = b +% 2
        c = c +% 4
        if (a as u32 *% 4) & 0x3FF != (c -% 100000 +% 4) & 0x3FF { bad = 1 }
        if (a as u16 *% 2) != (b -% 998) & 0x1FF { bad = 2 }
        seen = ticks.load()
    }
}
