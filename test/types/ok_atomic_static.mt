// mote: check
// Atomic statics shared with an ISR.
static count: Atomic<u8> = Atomic.new(0)
#[isr(PCINT0)]
fn on_change() { count.store(count.load() +% 1) }
