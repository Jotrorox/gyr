// std.str's find, find_from, eq and split at every length from 0 to 64 and
// every alignment (docs/stacks.md §8.4): a part runs find.mt's and eq.mt's
// byte loops, a host find.host.mt's words and eq.host.mt's overlapping
// loads, so each is checked against what the bytes say, a match at each
// position, none, a b before the start, every byte value.
use str

const X: u8 = 120   // 'x', the byte searched for
const Y: u8 = 121   // 'y' = X ^ 1: the byte the search's borrow could take for X

fn fill(buf: &mut [u8; 96], v: u8) {
    var i: usize = 0
    while i < 96 {
        buf[i] = v
        i += 1
    }
}

fn found(o: Option<usize>, want: usize) -> bool {
    match o {
        Some(i) => i == want,
        None => false,
    }
}

#[test]
fn find_no_match_at_every_length_and_offset() {
    var buf: [u8; 96] = [97; 96]
    for off in 0..16 {
        for len in 0..65 {
            let s = &buf[off..off + len]
            assert(str.find(s, X).is_none())
            assert(str.find_from(s, X, 0).is_none())
            assert(str.find_from(s, X, len).is_none())
            assert(str.find_from(s, X, len + 5).is_none())
        }
    }
}

#[test]
fn find_a_match_at_each_position() {
    var buf: [u8; 96] = [97; 96]
    for off in 0..8 {
        for len in 1..65 {
            for pos in 0..len {
                buf[off + pos] = X
                let s = &buf[off..off + len]
                assert(found(str.find(s, X), pos))
                assert(found(str.find_from(s, X, 0), pos))
                assert(found(str.find_from(s, X, pos), pos))
                if pos > 0 { assert(found(str.find_from(s, X, pos - 1), pos)) }
                assert(str.find_from(s, X, pos + 1).is_none())
                buf[off + pos] = 97
            }
        }
    }
}

// The first of two matches; the second from just past the first.
#[test]
fn find_the_first_of_two() {
    var buf: [u8; 96] = [97; 96]
    for off in 0..8 {
        for len in 2..65 {
            for pos in 0..len - 1 {
                let second = len - 1
                buf[off + pos] = X
                buf[off + second] = X
                let s = &buf[off..off + len]
                assert(found(str.find(s, X), pos))
                assert(found(str.find_from(s, X, pos + 1), second))
                buf[off + pos] = 97
                buf[off + second] = 97
            }
        }
    }
}

// A b just before the start, and X ^ 1 after it: what a word reaching back
// before the start would report.
#[test]
fn find_from_ignores_a_match_before_the_start() {
    var buf: [u8; 96] = [97; 96]
    for off in 0..8 {
        for len in 2..65 {
            for pos in 0..len - 1 {
                buf[off + pos] = X
                buf[off + pos + 1] = Y
                let s = &buf[off..off + len]
                assert(found(str.find(s, X), pos))
                assert(str.find_from(s, X, pos + 1).is_none())
                assert(found(str.find(s, Y), pos + 1))
                buf[off + pos] = 97
                buf[off + pos + 1] = 97
            }
        }
    }
}

// Every byte value as b, among neighbours that differ from it by one bit
// and by its high bit.
#[test]
fn find_every_byte_value() {
    var buf: [u8; 256] = [0; 256]
    var i: usize = 0
    while i < 256 {
        buf[i] = i as u8
        i += 1
    }
    var b: usize = 0
    while b < 256 {
        assert(found(str.find(&buf, b as u8), b))
        for off in 1..9 {
            let s = &buf[off..256]
            if b >= off { assert(found(str.find(s, b as u8), b - off)) } else { assert(str.find(s, b as u8).is_none()) }
        }
        b += 1
    }
    var hi: [u8; 64] = [128; 64]
    assert(str.find(&hi, 0).is_none())
    hi[37] = 0
    assert(found(str.find(&hi, 0), 37))
    var ff: [u8; 64] = [255; 64]
    assert(str.find(&ff, 254).is_none())
    ff[9] = 254
    assert(found(str.find(&ff, 254), 9))
}

#[test]
fn eq_at_every_length_and_alignment() {
    var a: [u8; 96] = [0; 96]
    var b: [u8; 96] = [0; 96]
    for oa in 0..8 {
        for ob in 0..3 {
            for len in 0..65 {
                var i: usize = 0
                while i < len {
                    a[oa + i] = (i * 7 + 3) as u8
                    b[ob + i] = (i * 7 + 3) as u8
                    i += 1
                }
                let x = &a[oa..oa + len]
                let y = &b[ob..ob + len]
                assert(str.eq(x, y))
                if len > 0 {
                    assert(!str.eq(x, &b[ob..ob + len - 1]))
                    assert(!str.eq(&a[oa..oa + len - 1], y))
                }
            }
        }
    }
}

#[test]
fn eq_a_difference_at_each_position() {
    var a: [u8; 96] = [0; 96]
    var b: [u8; 96] = [0; 96]
    for oa in 0..8 {
        let ob = (oa * 3 + 1) % 8
        for len in 1..65 {
            var i: usize = 0
            while i < len {
                a[oa + i] = (i * 5 + 1) as u8
                b[ob + i] = (i * 5 + 1) as u8
                i += 1
            }
            for pos in 0..len {
                let keep = b[ob + pos]
                b[ob + pos] = keep ^ 128
                assert(!str.eq(&a[oa..oa + len], &b[ob..ob + len]))
                b[ob + pos] = keep ^ 1
                assert(!str.eq(&a[oa..oa + len], &b[ob..ob + len]))
                b[ob + pos] = keep
            }
            assert(str.eq(&a[oa..oa + len], &b[ob..ob + len]))
        }
    }
}

// split on a byte over words of every length, the pieces against the
// bytes; lines through the same search.
#[test]
fn split_pieces_of_every_length() {
    var buf: [u8; 96] = [97; 96]
    for len in 0..30 {
        fill(&mut buf, 97)
        // pieces of len, 0, len + 3 bytes: "a…a,,a…a,a…a"
        buf[len] = 44
        buf[len + 1] = 44
        buf[2 * len + 2] = 44
        let total = 3 * len + 6
        let s = &buf[0..total]
        var it = str.split(s, 44)
        var k: usize = 0
        while let Some(p) = it.next() {
            if k == 0 { assert(p.len() == len) }
            if k == 1 { assert(p.len() == 0) }
            if k == 2 { assert(p.len() == len) }
            if k == 3 { assert(p.len() == len + 3) }
            k += 1
        }
        assert(k == 4)
        buf[2 * len + 2] = 10
        buf[len] = 13
        buf[len + 1] = 10
        var ln = str.lines(s)
        var m: usize = 0
        while let Some(p) = ln.next() {
            if m == 0 { assert(p.len() == len) }
            if m == 1 { assert(p.len() == len) }
            if m == 2 { assert(p.len() == len + 3) }
            m += 1
        }
        assert(m == 3)
    }
}

// each_split gives split's pieces, the last one included, the block in
// place.
#[test]
fn each_split_as_split() {
    var buf: [u8; 96] = [97; 96]
    for len in 0..30 {
        fill(&mut buf, 97)
        buf[len] = 44
        buf[len + 1] = 44
        buf[2 * len + 2] = 44
        let s = &buf[0..3 * len + 6]
        var it = str.split(s, 44)
        var k: usize = 0
        var bytes: usize = 0
        str.each_split(s, 44) { p =>
            match it.next() {
                Some(q) => assert(str.eq(p, q)),
                None => assert(false),
            }
            k += 1
            bytes += p.len()
        }
        assert(it.next().is_none())
        assert(k == 4)
        assert(bytes == 3 * len + 3)
    }
    let e: [u8; 0] = ""
    var n: usize = 0
    str.each_split(&e, 44) { p =>
        assert(p.len() == 0)
        n += 1
    }
    assert(n == 1)
    let t: [u8; 3] = ",x,"
    var m: usize = 0
    str.each_split(&t, 44) { p => m += 1 }
    assert(m == 3)
}

// hash is Goose's std hash(u8[:]): its values for a few strings (Goose's
// own, printed by its compiler), and a fold over every length from 0 to 64
// at every alignment below 8 (worked out by a Python transcription of
// Goose's function, which gives those values too).
#[test]
fn hash_as_goose() {
    let e: [u8; 0] = ""
    assert(str.hash(&e) == 0)
    let a: [u8; 1] = "a"
    assert(str.hash(&a) == 874251148392455296)
    let abc: [u8; 3] = "abc"
    assert(str.hash(&abc) == 1848462862301760801)
    let abcd: [u8; 4] = "abcd"
    assert(str.hash(&abcd) == 17121749069284296183)
    let hw: [u8; 11] = "hello world"
    assert(str.hash(&hw) == 9770121723617852649)
    let long: [u8; 36] = "0123456789abcdefghijklmnopqrstuvwxyz"
    assert(str.hash(&long) == 4339702259684998017)
    var buf: [u8; 96] = [0; 96]
    for off in 0..8 {
        var i: usize = 0
        while i < 80 {
            buf[off + i] = ((i * 37 + 11) & 255) as u8
            i += 1
        }
        var acc: u64 = 0
        for n in 0..65 { acc = acc *% 31 +% str.hash(&buf[off..off + n]) }
        assert(acc == 6274514890772113502)
    }
}
