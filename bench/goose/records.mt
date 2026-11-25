// records: build a log of N variant records (an event stream: ticks,
// moves, short messages, quits), then aggregate it four times by walking
// it. Ports Goose's records_var.goose at commit 1838de45.
//
// The log is a sequential array of a variable-mode enum on a data stack,
// [Event..; >..], as Goose's Event..[>..]: each record costs its tag and
// its own variant's payload, and the aggregate is a walk. Representation:
// Goose stores Say's text inline as u8[varint], a one-byte length and
// exactly its 4..15 letters; a variable-mode payload in Mote has a byte
// image of fixed size, so the text is a capped [u8; ..15], its one-byte
// length and room for 15 letters, and a Say record is 21 bytes whatever
// its text (Goose: 6 plus the letters). The other variants have Goose's
// sizes (Tick 1, Move 9, Quit 6).
use os.stdio
use std.fmt

const N: u32 = 16000000 // BENCH_N
const PASSES: u32 = 4

enum Event {
    Tick,
    Move { id: i32, dx: i16, dy: i16 },
    Say { id: i32, text: [u8; ..15] },
    Quit { id: i32, code: u8 },
}

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: i64) -> i64 { (x % (k as u64)) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

// A word of 4..15 letters from its own chain, so the caller's stream
// advances once per event whatever the variant is.
fn word(seed: u64) -> [u8; ..15] {
    var w: [u8; ..15] = []
    var r = xs_next(seed)
    let n = 4 + xs_mod(r, 12)
    for i in 0..n {
        r = xs_next(r)
        w.push((b'a' as i64 + xs_mod(r, 26)) as u8).unwrap()
    }
    w
}

fn main() {
    var log: [Event..; >..] = []
    var count: i64 = 0 // A sequential array counts bytes: Goose's log.len.
    var r: u64 = 12345
    for i in 0..N {
        r = xs_next(r)
        let k = xs_mod(r, 8)
        let id = xs_mod(r >> 3, 100000)
        if k < 4 {
            log.push(Event.Move {
                id: id as i32,
                dx: (xs_mod(r >> 20, 201) - 100) as i16,
                dy: (xs_mod(r >> 40, 201) - 100) as i16,
            })
        } else if k < 6 {
            log.push(Event.Say { id: id as i32, text: word(r) })
        } else if k < 7 {
            log.push(Event.Quit { id: id as i32, code: xs_mod(r >> 20, 256) as u8 })
        } else {
            log.push(Event.Tick)
        }
        count += 1
    }
    var total: i64 = 0
    for p in 0..PASSES {
        for e in log {
            total += match e {
                Event.Tick => 1,
                Event.Move { id, dx, dy } => id as i64 + dx as i64 + dy as i64,
                Event.Say { id, text } => id as i64 + text.len() as i64 + text[0] as i64,
                Event.Quit { id, code } => id as i64 + code as i64,
            }
        }
    }
    print_i64(count)
    print_i64(total)
}
