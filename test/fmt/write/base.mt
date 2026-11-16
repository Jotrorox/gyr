// mote: check
// size.mt without its format call: what the program is before the buffer
// formatter comes in (size.sh takes the difference).

static var OUT: [u8; 64] = [0; 64]
static var SEQ: u16 = 0
static var DELTA: i16 = 0
static var TEMP: q<8, 8> = 0.0
static var NAME: [u8; ..8] = []

fn main() -> never {
    loop {
        SEQ = (OUT[0] as u16) + (DELTA as u16) + (NAME.len() as u16) + ((TEMP as i16) as u16)
    }
}
