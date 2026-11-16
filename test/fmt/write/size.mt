// mote: check
// What the buffer formatter costs (docs/fmt.md §9.5; size.sh measures it
// against base.mt): one fmt.write that uses every conversion but the
// 64-bit ones — text, u32, i32, bool, a q<8,8>, a string — into a buffer
// main sends out byte by byte.
use fmt

static var OUT: [u8; 64] = [0; 64]
static var SEQ: u16 = 0
static var DELTA: i16 = 0
static var TEMP: q<8, 8> = 0.0
static var NAME: [u8; ..8] = []

fn main() -> never {
    loop {
        match fmt.write(&mut OUT, "{{\"seq\": {}, \"d\": {}, \"ok\": {}, \"c\": {}, \"node\": \"{}\"}}", SEQ,
            DELTA, DELTA > 0, TEMP, NAME) {
            Ok(n) => { SEQ = n as u16 }
            Err(full) => { SEQ = full.needed as u16 }
        }
    }
}
