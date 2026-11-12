// mote: build --sim --asm --target rp2040
// Compares and their bools after the size work (docs/thumb.md §6.1,
// §6.13), in main's listing: `v > 0 && v < lim` is two compares and
// their branches, the join's bool never made (thumb_bool_joins); `!(v
// >= 7)` branches on the inverse condition; `flag = xs[0] == 3` is
// ARMv6-M's six bytes (movs #0 before the compare, movs #1 after a bne
// over it); `acc | 15` of a byte is stored without a uxtb (orrs of two
// bytes fits); `cnt - 1`'s check reads the subs's N flag, the cmp #0
// after it left out. fuse.run.sim and fuse_v8m.run.sim (the RP2350)
// check the results.
static var xs: [u32; 4] = [3, 0, 7, 9]
static var lim: u32 = 5
static var cnt: u8 = 5
static var acc: u8 = 0x21
static var hits: u32 = 0
static var out: [u32; 4] = [0, 0, 0, 0]
static var flag: bool = false
static var left: u8 = 0

fn main() {
    for i in 0..4 {
        let v = xs[i]
        if v > 0 && v < lim {
            hits = hits + 1
        }
        if !(v >= 7) {
            out[i] = v
        } else {
            out[i] = 100
        }
    }
    flag = xs[0] == 3
    acc = acc | 15
    left = cnt - 1
}
