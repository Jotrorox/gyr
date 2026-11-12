// mote: size --sim --target attiny85
// The from_bytes and Framed fuzz (docs/bytes.md §9), run on the simulated
// ATtiny85: test/fuzz_bytes.sh runs it with a new seed again and again for
// a fixed time, and fuzz.run.sim runs it once with a fixed seed. The seed
// is the three bytes the script writes into GPIOR0..2 before the first
// instruction (docs/sim.md §9.1, `at 0us: mem`); xorshift32 makes the
// bytes from it. Each of ROUNDS rounds
//
//   - feeds from_bytes<Sample> a random slice of 0..20 bytes: random ones,
//     or a good Sample's bytes with one byte changed, and checks the result
//     against what the verifier must do: Ok exactly when the slice holds 13
//     bytes and the length byte of node is at most 8, and then a value
//     whose node.len() is at most 8 and whose to_bytes() is the slice's
//     first 13 bytes; Err(Short) exactly when it holds fewer;
//   - builds a stream of random bytes (zeros among them) with good frames
//     of random Samples put in after a zero, ending in a zero and a marker
//     frame, and reads it with bytes.Framed: every frame delivered is at
//     most 32 bytes, from_bytes on it gives Err or a value that checks as
//     above, every good frame put in is delivered, in order, and the
//     marker comes.
//
// Any failed check counts in `fails`; the run ends at main's return
// (`break`). A trap would reset the part, a hang would run into the
// script's `until`, and a store the write hook forbids is an error of its
// own: the script expects none of them.
use std.bytes

struct Sample wire { seq: u16, temp: q<8, 8>, node: [u8; ..8] }

const ROUNDS: u16 = 24
const MARKER: u16 = 0xbeef

static var rng: u32 = 0
static var rounds: u16 = 0
static var oks: u16 = 0       // slices from_bytes accepted
static var frames: u16 = 0    // frames Framed delivered
static var fails: u8 = 0

fn fail() { fails = fails +% 1 }

fn rand() -> u8 {
    var x = rng
    x = x ^ (x << 13)
    x = x ^ (x >> 17)
    x = x ^ (x << 5)
    rng = x
    x as u8
}

fn sample(seq: u16) -> Sample {
    var s = Sample { seq: seq, temp: 0, node: [] }
    s.temp = ((rand() as u16) << 8 | rand() as u16) as q<8, 8>
    let n = rand() % 9
    for _ in 0..n { s.node.push(rand()) }
    s
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    for i in 0..a.len() {
        if a[i] != b[i] { return false }
    }
    true
}

// from_bytes on data, checked against the verifier's rule for Sample.
fn verify(data: &[u8]) {
    let good = data.len() >= 13 && data[4] <= 8
    match bytes.from_bytes<Sample>(data) {
        Ok(s) => {
            oks = oks +% 1
            if !good || s.node.len() > 8 { fail() }
            let b = s.to_bytes()
            if !same(&b, &data[0..13]) { fail() }
        }
        Err(e) => {
            if good { fail() }
            if (e == bytes.Error.Short) != (data.len() < 13) { fail() }
            if e != bytes.Error.Short && e != bytes.Error.Length { fail() }
        }
    }
}

fn round_from_bytes() {
    var buf: [u8; 20] = [0; 20]
    if rand() % 2 == 0 {
        for i in 0..20 { buf[i] = rand() }
    } else {
        let b = sample(rand() as u16).to_bytes()
        for i in 0..13 { buf[i] = b[i] }
        buf[(rand() % 13) as usize] = rand()
    }
    let n = (rand() % 21) as usize
    verify(&buf[0..n])
}

// A byte source over a stream the test fills.
struct Stream { data: [u8; ..112], pos: usize }

async fn read(s: &mut Stream) -> u8 {
    if s.pos >= s.data.len() { return 0 }
    let b = s.data[s.pos]
    s.pos = s.pos + 1
    b
}

fn put_frame(st: &mut Stream, s: Sample) {
    let f = bytes.frame(s.to_bytes())
    for b in f { st.data.push(b) }
}

fn round_framed() {
    var st = Stream { data: [], pos: 0 }
    var want: [u16; ..3] = []
    let parts = rand() % 4
    for _ in 0..parts {
        let junk = rand() % 12
        for _ in 0..junk {
            var b = rand()
            if b < 32 { b = 0 }
            st.data.push(b)
        }
        if rand() % 2 == 0 && want.len() < 3 {
            let seq = (rand() as u16) % 1000
            st.data.push(0)
            put_frame(&mut st, sample(seq))
            want.push(seq)
        }
    }
    st.data.push(0)
    put_frame(&mut st, sample(MARKER))
    var framed = bytes.Framed(&mut st, max = 32)
    var seen: usize = 0
    for _ in 0..16 {
        let f = framed.next().block()
        frames = frames +% 1
        if f.len() > 32 { fail() }
        verify(f)
        if let Ok(s) = bytes.from_bytes<Sample>(f) {
            if s.seq == MARKER {
                if seen != want.len() { fail() }
                return
            }
            if seen < want.len() && s.seq == want[seen] { seen = seen + 1 }
        }
    }
    fail()   // no marker
}

fn main() {
    rng = (GPIOR0 as u8 as u32) << 16 | (GPIOR1 as u8 as u32) << 8 | GPIOR2 as u8 as u32 | 0x5a000000
    for _ in 0..ROUNDS {
        round_from_bytes()
        round_framed()
        rounds = rounds + 1
    }
}
