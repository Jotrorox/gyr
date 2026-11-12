// mote: check --target rp2040
// A buffer's static claimed twice, and named after its claim (docs/dma.md
// §1): only the handle the claim gave reaches it.
use hal.dma

static var BUF: [u8; 4] = [0; 4]

fn main() {
    let b = dma.buffer(&mut BUF)
    BUF[0] = 1 // error@+0: static 'BUF' is claimed by `b`, so nothing else may use it: reach it through `b`
    let c = dma.buffer(&mut BUF) // error@+0: static 'BUF' already claimed by `b`
    b.leak()
    c.leak()
}
