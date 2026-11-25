// mote: size --host linux-aarch64
// A static that is not `var` but lives in RAM is written: a Critical<T>'s
// set, an Atomic's store. The AArch64 backend once placed every
// initialised static that is not `var` in .rodata, and the first store to
// `level` faulted (SIGBUS on macOS, test/ir/unwrap.mt in the native corpus);
// it places them as the part backends do: by the IR's space, `level` in
// .data, `limit` (a constant in flash) in .rodata.
static level: Critical<u16> = Critical.new(500)
static count: Atomic<u32> = Atomic.new(0)
static limit: [u16; 2] = [100, 200]

fn main() -> u16 {
    level.set(limit[1])
    count.store(7)
    level.get() + count.load() as u16
}
