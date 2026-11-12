// mote: ir --after reach --verify --target rp2350
// On ARMv8-M Main (the RP2350) an Atomic's add, sub and swap of one, two
// or four bytes lower to a retry loop (docs/ir.md §2.4): `ldrex` of the
// static, the new value, `strex` of it, and back to the `ldrex` while the
// status is not 0; swap gives the old value. A load and a store stay
// atomic_load and atomic_store, and a Critical's get and set too.
static hits: Atomic<u32> = Atomic.new(0)
static level: Atomic<u16> = Atomic.new(0)
static flag: Atomic<u8> = Atomic.new(0)
static wide: Critical<u32> = Critical.new(0)

fn main() -> u32 {
    hits.add(1)
    level.sub(2)
    let was = flag.swap(1)
    wide.set(hits.load() +% was as u32)
    wide.get()
}
