// mote: size --checks --host linux-aarch64
// Check elimination tracks 64-bit registers (docs/passes.md §5, task 77):
// on a 64-bit host every index is a usize, and before it none was proven
// (std.crypto.sha256's #[checkfree] compress did not build). Proven here:
// a loop's index, a masked one, a byte cast up, a bound from a branch, a
// u64 sum of small values. What stays: an unknown index, a usize add of
// an unknown value, a sum that may wrap, and an add below a u64 bound that
// int64 holds as negative (unknown, so unproven: sound, not exact).
static var T: [u32; 16] = [0; 16]
static var BIG: u64 = 0

fn sum16(a: &[u32; 16]) -> u32 {
    var s: u32 = 0
    for i in 0..16 { s +%= a[i] }
    s
}

fn masked(a: &[u32; 16], i: usize) -> u32 { a[i & 15] +% a[(i + 9) & 15] }

fn by_byte(a: &[u32; 16], b: u8) -> u32 { a[(b >> 4) as usize] }

fn guarded(a: &[u32; 16], i: usize) -> u32 {
    if i < 16 { a[i] } else { 0 }
}

fn small_sum(x: u8, y: u8) -> u64 { (x as u64) + (y as u64) * 1000 }

fn unbounded(a: &[u32; 16], i: u64) -> u32 { a[i as usize] }

fn may_wrap(x: u64, y: u64) -> u64 { x + y }

fn huge_bound(a: &[u32; 16], i: u64) -> u32 {
    if i < 0xFFFF_FFFF_FFFF_FFF0 { a[(i & 7) as usize] +% (i + 1) as u32 } else { 0 }
}

fn main() {
    let b = BIG
    let s = sum16(&T) +% masked(&T, b as usize) +% by_byte(&T, b as u8) +% guarded(&T, b as usize)
    let t = small_sum(b as u8, 7) +% may_wrap(b, 1)
    T[0] = s +% (t as u32) +% unbounded(&T, b) +% huge_bound(&T, b)
}
