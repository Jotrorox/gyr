// strlist: generate a text of N space-separated random words (3..20
// letters), split it into a list of owned strings, then scan the list
// four times, summing each word's length and first and last letters.
// Ports Goose's strlist.goose at commit 1838de45.
//
// Goose's list is a u8[][>..], a growing array of inline byte strings, one
// contiguous block len | (len | bytes)* built with no allocation, and
// iterated (it is sequential: its elements differ in size). Mote has no
// array of variable-size byte strings yet ([[u8]; >..] is not supported:
// a [u8] element has no fixed size), so the list is that block written out
// by hand: a growing [u8; >..] of (length, bytes) records, the length one
// byte (Goose's is a u32: a word here has at most 20 letters), its count
// kept beside it as Goose's header keeps it, and the scan a walk over it.
// each_split is Goose's std function, given its block as a trailing block.
use os.stdio
use std.fmt

const N: u32 = 8000000 // BENCH_N
const PASSES: u32 = 4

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

// f(part) for each part of s between separators, the last one included.
fn each_split(s: &[u8], sep: u8, f: fn(&[u8])) {
    var start: usize = 0
    for i in 0..s.len() {
        if s[i] == sep {
            f(&s[start..i])
            start = i + 1
        }
    }
    f(&s[start..s.len()])
}

fn main() {
    // One text buffer of space-separated random words.
    var text: [u8; >..] = []
    var r: u64 = 12345
    for i in 0..N {
        r = xs_next(r)
        let wl = 3 + xs_mod(r, 18)
        for j in 0..wl {
            r = xs_next(r)
            text.push((b'a' as i64 + xs_mod(r, 26)) as u8)
        }
        text.push(b' ')
    }
    // Split it into a flat list of strings; the trailing separator yields
    // an empty part, which is not a word.
    var words: [u8; >..] = []
    var count: i64 = 0
    each_split(&text, b' ') { w =>
        if w.len() > 0 {
            words.push(w.len() as u8)
            for c in w { words.push(c) }
            count += 1
        }
    }
    // Scan the list repeatedly: length and first/last character of each word.
    var total: i64 = 0
    for p in 0..PASSES {
        var at: usize = 0
        while at < words.len() {
            let n = words[at] as usize
            total += n as i64 + words[at + 1] as i64 + words[at + n] as i64
            at += n + 1
        }
    }
    print_i64(count)
    print_i64(total)
}
