// mote: size --tasks
// Two tasks on the full executor of an AVR part: one toggles PB5 every
// 100 ms, the other forwards what the program's own PCINT0 handler
// counts into a Channel to PB4 (odd counts high, even ones low).
use exec.full.{Channel}
use hal.{gpio, timer}

static EDGES: Channel<u8, 4> = Channel.new()
static N: Atomic<u8> = Atomic.new(0)

#[isr(PCINT0)]
fn edge() {
    N.add(1)
    let _ = EDGES.try_send(N.load())
}

async fn mirror(out: gpio.Output) -> never {
    var o = out
    loop {
        let n = await EDGES.recv()
        if n & 1 == 1 { o.set_high() } else { o.set_low() }
    }
}

async fn main() {
    gpio.pin(PB0).input(pullup).leak()
    PCMSK0 = 0x01         // PB0 raises PCINT0 on any change
    PCICR = 0x01
    spawn mirror(gpio.pin(PB4).output())
    var led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        await timer.after(100.ms())
    }
}
