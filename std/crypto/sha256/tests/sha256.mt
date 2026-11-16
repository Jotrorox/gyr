// std.crypto.sha256 under `mote test` (docs/accel.md §9): FIPS 180-4's
// examples by the software, whole and in pieces, and by hash(), which
// under --target rp2350 is the SHA-256 block's engine; the trait's
// method on the software's struct.
use std.crypto.sha256

const EMPTY: [u8; 0] = []
const ABC: [u8; 3] = "abc"
const M448: [u8; 56] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"

// The first and last bytes of FIPS 180-4's digests of the three.
fn ends(d: &[u8; 32], first: u8, second: u8, last: u8) -> bool { d[0] == first && d[1] == second && d[31] == last }

#[test]
fn abc() {
    var s = sha256.new()
    s.update(&ABC)
    let d = s.finish()
    assert(ends(&d, 0xba, 0x78, 0xad))
}

#[test]
fn in_pieces() {
    var s = sha256.new()
    s.update(&M448[0..1])
    s.update(&M448[1..40])
    s.update(&M448[40..56])
    assert(ends(&s.finish(), 0x24, 0x8d, 0xc1))
    s.update(&ABC)
    assert(ends(&s.finish(), 0xba, 0x78, 0xad))   // finish starts it again
}

#[test]
fn hash_vectors() {
    assert(ends(&sha256.hash(&EMPTY).block(), 0xe3, 0xb0, 0x55))
    assert(ends(&sha256.hash(&ABC).block(), 0xba, 0x78, 0xad))
    assert(ends(&sha256.hash(&M448).block(), 0x24, 0x8d, 0xc1))
}

#[test]
fn through_the_trait() {
    var s = sha256.new()
    assert(ends(&s.digest(&ABC).block(), 0xba, 0x78, 0xad))
}
