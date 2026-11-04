// mote: build --target attiny85 -o -
// The Intel HEX image (docs/avr.md §11): records of 16 bytes, type 00,
// and the end-of-file record; `-o -` writes it to stdout, so the one-line
// bar goes to stderr. The same file is what `mote sim PROG.hex` loads.
// The ISR keeps a vector table (up to TIMER0_OVF, §4), so the image takes
// more than one record.
static n: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() { n.add(1) }

fn main() -> never { loop {} }
