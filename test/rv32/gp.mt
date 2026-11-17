// mote: build --target rv32full --sim --asm
// Statics through gp (docs/rv32.md §5, §6.2): the startup sets gp to the
// statics' base (0x20000000, one lui: every static is within 2 KiB of it)
// and every access is gp and an offset, no lui; an address passed on is
// one addi from gp. A byte's swap of 0 at a constant address is one
// amoand.w of a constant (§6.5), and the and that takes the old byte is
// the byte's normalisation too (§6.1), as the andi after srli 31 in
// clock_init is none. clock_init, a leaf naming none of a0..a4, has its
// scratch registers t2 and t0 renamed into the compressed set (§6.12),
// a0 and a1: its stores are c.sw, its loads c.lw. gp.run.sim checks the
// values.
static var count: u32 = 0
static var ring: [u8; 8] = [0; 8]
static var head: u8 = 0
static READY: Atomic<u8> = Atomic.new(0)
static var ok: u8 = 0

fn fill(p: &mut [u8; 8]) {
    p[0] = 1
    p[1] = 2
    p[2] = 3
    p[3] = 4
}

fn main() {
    READY.store(5)
    let was = READY.swap(0)
    count = was as u32 + 1
    ring[head & 7] = was
    head +%= 1
    fill(&mut ring)
    if count == 6 && READY.load() == 0 && head == 1 && ring[0] == 1 && ring[3] == 4 {
        ok = 1
    }
}
