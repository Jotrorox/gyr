// mote: check
// The AArch64 runtime's __mote_memcpy (docs/host.md §17), run natively by
// ../../run.sh: a struct of each size copied whole (over 32 bytes the
// selector calls the helper), then every byte checked: 16 at a time
// with the last 16 overlapping, under 16 the first and last 8, 4, 2 or 1;
// and a growing array's extend of every length lo 0 to 40, lo
// unaligned starts (docs/stacks.md §8.1). The bytes come lo a static,
// so that nothing folds them.
static var SEED: u8 = 3

struct S33 { b: [u8; 33] }

fn copied33() -> usize {
    var a = S33 { b: [0; 33] }
    for i in 0..33 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S33 { b: [9; 33] }
    c = a
    var bad: usize = 0
    for i in 0..33 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S40 { b: [u8; 40] }

fn copied40() -> usize {
    var a = S40 { b: [0; 40] }
    for i in 0..40 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S40 { b: [9; 40] }
    c = a
    var bad: usize = 0
    for i in 0..40 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S47 { b: [u8; 47] }

fn copied47() -> usize {
    var a = S47 { b: [0; 47] }
    for i in 0..47 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S47 { b: [9; 47] }
    c = a
    var bad: usize = 0
    for i in 0..47 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S48 { b: [u8; 48] }

fn copied48() -> usize {
    var a = S48 { b: [0; 48] }
    for i in 0..48 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S48 { b: [9; 48] }
    c = a
    var bad: usize = 0
    for i in 0..48 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S49 { b: [u8; 49] }

fn copied49() -> usize {
    var a = S49 { b: [0; 49] }
    for i in 0..49 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S49 { b: [9; 49] }
    c = a
    var bad: usize = 0
    for i in 0..49 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S63 { b: [u8; 63] }

fn copied63() -> usize {
    var a = S63 { b: [0; 63] }
    for i in 0..63 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S63 { b: [9; 63] }
    c = a
    var bad: usize = 0
    for i in 0..63 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S64 { b: [u8; 64] }

fn copied64() -> usize {
    var a = S64 { b: [0; 64] }
    for i in 0..64 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S64 { b: [9; 64] }
    c = a
    var bad: usize = 0
    for i in 0..64 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S65 { b: [u8; 65] }

fn copied65() -> usize {
    var a = S65 { b: [0; 65] }
    for i in 0..65 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S65 { b: [9; 65] }
    c = a
    var bad: usize = 0
    for i in 0..65 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S100 { b: [u8; 100] }

fn copied100() -> usize {
    var a = S100 { b: [0; 100] }
    for i in 0..100 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S100 { b: [9; 100] }
    c = a
    var bad: usize = 0
    for i in 0..100 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S120 { b: [u8; 120] }

fn copied120() -> usize {
    var a = S120 { b: [0; 120] }
    for i in 0..120 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S120 { b: [9; 120] }
    c = a
    var bad: usize = 0
    for i in 0..120 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S129 { b: [u8; 129] }

fn copied129() -> usize {
    var a = S129 { b: [0; 129] }
    for i in 0..129 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S129 { b: [9; 129] }
    c = a
    var bad: usize = 0
    for i in 0..129 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S255 { b: [u8; 255] }

fn copied255() -> usize {
    var a = S255 { b: [0; 255] }
    for i in 0..255 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S255 { b: [9; 255] }
    c = a
    var bad: usize = 0
    for i in 0..255 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

struct S1000 { b: [u8; 1000] }

fn copied1000() -> usize {
    var a = S1000 { b: [0; 1000] }
    for i in 0..1000 { a.b[i] = (i * 7) as u8 +% SEED }
    var c = S1000 { b: [9; 1000] }
    c = a
    var bad: usize = 0
    for i in 0..1000 { if c.b[i] != (i * 7) as u8 +% SEED { bad += 1 } }
    bad
}

#[test]
fn copies_every_size() {
    assert(copied33() == 0)
    assert(copied40() == 0)
    assert(copied47() == 0)
    assert(copied48() == 0)
    assert(copied49() == 0)
    assert(copied63() == 0)
    assert(copied64() == 0)
    assert(copied65() == 0)
    assert(copied100() == 0)
    assert(copied120() == 0)
    assert(copied129() == 0)
    assert(copied255() == 0)
    assert(copied1000() == 0)
}

#[test]
fn extends_every_length() {
    var src: [u8; 48] = [0; 48]
    for i in 0..48 { src[i] = (i * 5) as u8 +% SEED }
    var b: [u8; >..] = []
    var at: usize = 0
    for n in 0..41 {
        let lo = n % 7
        b.extend(&src[lo..lo + n])
        for i in 0..n { assert(b[at + i] == src[lo + i]) }
        at += n
        assert(b.len() == at)
    }
}
