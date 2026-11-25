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
// std `hash(u8[:])`, `next_pow2`, `each_split` and `text.append` are written
// out below with Goose's algorithms (std.str's push_bytes is the append);
// the hash's u64 products wrap, as Goose's do.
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

const K1: u64 = 11400714819323198485
const K2: u64 = 15485907386658061715

fn rotl(x: u64, n: u32) -> u64 { (x << n) | (x >> (64 - n)) }

// The 8 bytes of s from i, and the 4 bytes, little-endian.
fn hash_le64(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 8]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24 | (c[4] as u64) << 32 | (c[5] as u64) << 40 | (c[6] as u64) << 48 | (c[7] as u64) << 56
}

fn hash_le32(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 4]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24
}

// Bytes, 8 at a time, the length the seed; keys longer than 24 bytes take
// hash_lanes.
fn hash(s: &[u8]) -> u64 {
    let n = s.len()
    if n > 24 { return hash_lanes(s) }
    var h = n as u64 *% K1
    var w: u64 = 0
    if n > 8 {
        var i: usize = 0
        while i < n - 8 {
            h = (h ^ hash_le64(s, i)) *% K1
            h = rotl(h, 29)
            i += 8
        }
        w = hash_le64(s, n - 8)
    } else if n >= 4 {
        w = hash_le32(s, 0) | hash_le32(s, n - 4) << 32
    } else if n > 0 {
        w = s[0] as u64 | (s[n >> 1] as u64) << 8 | (s[n - 1] as u64) << 16
    }
    h = (h ^ w) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
}

fn hash_lanes(s: &[u8]) -> u64 {
    let n = s.len()
    var h = n as u64 *% K1
    var g = h ^ 0x9E3779B97F4A7C15
    var i: usize = 0
    while i < n - 24 {
        h = (h ^ hash_le64(s, i)) *% K1
        h = rotl(h, 29)
        g = (g ^ hash_le64(s, i + 8)) *% K1
        g = rotl(g, 29)
        i += 16
    }
    h = h ^ rotl(g, 31)
    while i < n - 8 {
        h = (h ^ hash_le64(s, i)) *% K1
        h = rotl(h, 29)
        i += 8
    }
    h = (h ^ hash_le64(s, n - 8)) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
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
        str.push_bytes(&mut text, &dict[k])
        text.push(32)
    }
    // Split (Goose's each_split on ' '): one contiguous block of slices; the
    // trailing separator yields an empty part, which is not a word.
    var words: [&[u8]; >..] = []
    var start: usize = 0
    for i in 0..text.len() {
        if text[i] == 32 {
            let it = &text[start..i]
            if it.len() > 0 { words.push(it) }
            start = i + 1
        }
    }
    let last = &text[start..text.len()]
    if last.len() > 0 { words.push(last) }
    // Count, in an open-addressed map whose keys are slices into the text.
    var nslots = next_pow2(vocab as u64 * 4)
    if nslots < 16 { nslots = 16 }
    let mask = nslots - 1
    var slots: [Slot; >..] = []
    for i in 0..nslots { slots.push(Slot { key: &text[0..0], count: 0 }) }
    var distinct: i64 = 0
    for w in words {
        let key = w
        var idx = hash(key) & mask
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
