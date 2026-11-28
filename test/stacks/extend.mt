// mote: size --stacks
// extend (docs/stacks.md §8.1): a slice's elements appended in order, as
// a loop of pushes would; on a part each a push with its checks, on a
// host one copy (test/stacks/host.sh runs this natively). Every length
// from 0 to 20 is appended from a byte array (the host's copy takes 8 at
// a time, then the last 8; under 8, 4, 2 or 1 from each end), a literal
// (a known count, unrolled), through a parameter (an instance per stack),
// from the array's own front, and u16s (the count in bytes, not elements);
// a capped array takes all of a slice or none of it.
fn add(to: &mut [u8; >..], s: &[u8]) { to.extend(s) }

fn main() {
    var src: [u8; 24] = [0; 24]
    for i in 0..24 { src[i] = (i * 7 + 1) as u8 }
    var buf: [u8; >..] = []
    var want: usize = 0
    for n in 0..21 {
        let at = buf.len()
        buf.extend(&src[3..3 + n])
        want += n
        assert(buf.len() == want)
        for i in 0..n { assert(buf[at + i] == src[3 + i]) }
    }
    buf.extend(b"abcdefghijk")
    assert(buf.len() == want + 11)
    assert(buf[want] == 97)
    assert(buf[want + 10] == 107)
    add(&mut buf, b"")
    add(&mut buf, &src[0..2])
    assert(buf.len() == want + 13)
    assert(buf[want + 12] == 8)
    buf.extend(&buf[0..1])
    assert(buf[buf.len() - 1] == 22)
    var ws: [u16; >..] = []
    let w: [u16; 5] = [1000, 2000, 3000, 4000, 5000]
    ws.extend(&w)
    ws.extend(&w[3..5])
    assert(ws.len() == 7)
    assert(ws[4] == 5000)
    assert(ws[6] == 5000)
    assert(ws[5] == 4000)
    var cap: [u8; ..12] = []
    assert(cap.extend(&src[0..9]).is_some())
    assert(cap.extend(&src[0..4]).is_none())
    assert(cap.len() == 9)
    assert(cap.extend(b"xyz").is_some())
    assert(cap.len() == 12)
    assert(cap[8] == 57)
    assert(cap[11] == 122)
}
