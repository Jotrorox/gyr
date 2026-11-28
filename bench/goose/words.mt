// words: count word frequencies over a text of N words. A vocabulary of
// random words is built, a text of N words is drawn from it with a skew
// towards the front, the text is split into words (slices into the text), and
// the words are counted in an open-addressed table whose keys are slices into
// the text, so no key is ever copied. Prints the word count, the distinct
// words and a checksum over the table. A port of Goose's
// bench/goose/words.goose at commit 1838de45 (the hand-written table, the row
// Goose's summary headline uses; words_dictionary.goose is the std
// dictionary variant).
//
// Representation: Goose's `u8[..MAXW]` vocabulary entries are capped arrays
// `[u8; ..20]` here, its slices `u8[]`/`u8[:]` are `&[u8]` into the text, and
// its text, word list and table are growing arrays, as in Goose. Goose's
// std `next_pow2` is written out below with Goose's algorithm; its std
// `hash(u8[:])` is std.str's hash (the same function), its `each_split`
// std.str's each_split, its `text.append` a growing array's extend, and its
// slice `==` std.str's eq.
use os.stdio
use std.fmt
use std.str

const N: u32 = 16000000 // BENCH_N
const MAXW: u32 = 20

struct Slot { key: &[u8], count: i32 }

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

// --- Goose's std ----------------------------------------------------------------

// The smallest power of two that is at least max(x, 1).
fn next_pow2(x: u64) -> u64 {
    if x <= 1 { return 1 }
    var v = x - 1
    v |= v >> 1
    v |= v >> 2
    v |= v >> 4
    v |= v >> 8
    v |= v >> 16
    v |= v >> 32
    v + 1
}

fn main() {
    let vocab = N / 10 + 16
    var r: u64 = 12345
    // A vocabulary of fixed-capacity words, so it stays randomly indexable.
    var dict: [[u8; ..MAXW]; >..] = []
    for i in 0..vocab {
        var w: [u8; ..MAXW] = []
        r = xs_next(r)
        let n = 3 + xs_mod(r, 12)
        for j in 0..n {
            r = xs_next(r)
            w.push((97 + xs_mod(r, 26)) as u8).unwrap()
        }
        dict.push(w)
    }
    // A text of N words drawn with a skew towards the front of the vocabulary.
    var text: [u8; >..] = []
    for i in 0..N {
        r = xs_next(r)
        let a = xs_mod(r, vocab as u64)
        let k = (a * a) / vocab as i64
        text.extend(&dict[k])
        text.push(32)
    }
    // Split (Goose's std each_split on ' ', std.str's here): one contiguous
    // block of slices; the trailing separator yields an empty part, which
    // is not a word.
    var words: [&[u8]; >..] = []
    str.each_split(&text, 32) { it =>
        if it.len() > 0 { words.push(it) }
    }
    // Count, in an open-addressed map whose keys are slices into the text.
    var nslots = next_pow2(vocab as u64 * 4)
    if nslots < 16 { nslots = 16 }
    let mask = nslots - 1
    var slots: [Slot; >..] = []
    for i in 0..nslots { slots.push(Slot { key: &text[0..0], count: 0 }) }
    var distinct: i64 = 0
    for w in words {
        let key = w
        var idx = str.hash(key) & mask
        loop {
            if slots[idx].count == 0 {
                slots[idx].key = key
                slots[idx].count = 1
                distinct += 1
                break
            }
            if str.eq(slots[idx].key, key) {
                slots[idx].count = slots[idx].count + 1
                break
            }
            idx = (idx + 1) & mask
        }
    }
    var total: i64 = 0
    for s in &slots {
        if s.count > 0 { total += s.count as i64 * (s.key.len() as i64 + s.key[0] as i64) }
    }
    print_i64(words.len() as i64)
    print_i64(distinct)
    print_i64(total)
}
