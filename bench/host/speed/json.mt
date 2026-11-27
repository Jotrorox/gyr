// json: a JSON tokeniser (RFC 8259's tokens: the six structural
// characters, strings with every escape, numbers by the grammar, true,
// false and null; whitespace skipped) over a text of MB megabytes, REPS
// times. The text, an array of records from xorshift64, is generated before
// the clock starts; only the passes are timed. Prints each kind's count and
// the bytes of the strings and numbers on stdout, the passes' nanoseconds
// on stderr (bench/host/run.sh, bench/host/results.md). c/json.c is the
// same in C, statement for statement.
use os.clock
use os.stdio
use std.fmt
use std.str

const MB: u32 = 32 // BENCH_MB
const REPS: u32 = 16 // BENCH_REPS

const QUOTE: u8 = 34
const BSLASH: u8 = 92

fn xs(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

// k lowercase letters, a draw each; the generator's state after them.
fn letters(buf: &mut [u8; >..], r: u64, k: u64) -> u64 {
    var x = r
    for _ in 0..k {
        x = xs(x)
        buf.push((97 + x % 26) as u8)
    }
    x
}

// Records until the text holds at least `target` bytes.
fn gen(buf: &mut [u8; >..], target: usize) {
    var r: u64 = 88172645463325252
    buf.push(91)
    var first = true
    while buf.len() < target {
        if !first {
            buf.push(44)
            r = xs(r)
            if r % 4 == 0 {
                buf.push(10)
                buf.push(32)
                buf.push(32)
            }
        }
        first = false
        str.push_bytes(buf, "{\"id\":")
        r = xs(r)
        str.push_u32(buf, (r % 1000000) as u32)
        str.push_bytes(buf, ",\"name\":\"")
        r = xs(r)
        r = letters(buf, r, 3 + r % 10)
        str.push_bytes(buf, "\",\"tags\":[")
        r = xs(r)
        let nt = r % 4
        for t in 0..nt {
            if t > 0 { buf.push(44) }
            buf.push(QUOTE)
            r = xs(r)
            r = letters(buf, r, 2 + r % 6)
            buf.push(QUOTE)
        }
        str.push_bytes(buf, "],\"score\":")
        r = xs(r)
        if r % 2 == 0 { buf.push(45) }
        r = xs(r)
        str.push_u32(buf, (r % 100000) as u32)
        buf.push(46)
        r = xs(r)
        str.push_u32(buf, (10 + r % 90) as u32)
        r = xs(r)
        if r % 3 == 0 {
            buf.push(101)
            r = xs(r)
            if r % 2 == 0 { buf.push(43) } else { buf.push(45) }
            r = xs(r)
            str.push_u32(buf, (r % 30) as u32)
        }
        r = xs(r)
        if r % 2 == 0 { str.push_bytes(buf, ",\"ok\":true") } else { str.push_bytes(buf, ",\"ok\":false") }
        r = xs(r)
        if r % 2 == 0 {
            str.push_bytes(buf, ",\"next\":null")
        } else {
            str.push_bytes(buf, ",\"next\":{\"id\":")
            r = xs(r)
            str.push_u32(buf, (r % 1000) as u32)
            buf.push(125)
        }
        str.push_bytes(buf, ",\"esc\":\"a\\\"b\\\\c\\n\\u00e9\\/\"}")
    }
    buf.push(93)
}

fn is_digit(b: u8) -> bool { b >= 48 && b <= 57 }

fn is_hex(b: u8) -> bool { is_digit(b) || (b >= 97 && b <= 102) || (b >= 65 && b <= 70) }

// The tokens of s counted into c: 0 `{`, 1 `}`, 2 `[`, 3 `]`, 4 `:`, 5
// `,`, 6 strings, 7 numbers, 8 true, 9 false, 10 null, 11 the bytes of the
// strings (with their quotes) and the numbers. False at the first byte
// that starts no token or breaks one.
fn tokenize(s: &[u8], c: &mut [u64; 12]) -> bool {
    let n = s.len()
    var i: usize = 0
    while i < n {
        let b = s[i]
        if b == 32 || b == 10 || b == 13 || b == 9 {
            i += 1
        } else if b == 123 {
            c[0] += 1
            i += 1
        } else if b == 125 {
            c[1] += 1
            i += 1
        } else if b == 91 {
            c[2] += 1
            i += 1
        } else if b == 93 {
            c[3] += 1
            i += 1
        } else if b == 58 {
            c[4] += 1
            i += 1
        } else if b == 44 {
            c[5] += 1
            i += 1
        } else if b == QUOTE {
            let start = i
            i += 1
            loop {
                if i >= n { return false }
                let d = s[i]
                if d == QUOTE { break }
                if d == BSLASH {
                    if i + 1 >= n { return false }
                    let e = s[i + 1]
                    if e == 117 {
                        if i + 6 > n { return false }
                        if !is_hex(s[i + 2]) || !is_hex(s[i + 3]) || !is_hex(s[i + 4]) || !is_hex(s[i + 5]) {
                            return false
                        }
                        i += 6
                    } else if e == QUOTE || e == BSLASH || e == 47 || e == 98 || e == 102 || e == 110 || e == 114 || e == 116 {
                        i += 2
                    } else {
                        return false
                    }
                } else if d < 32 {
                    return false
                } else {
                    i += 1
                }
            }
            i += 1
            c[6] += 1
            c[11] += (i - start) as u64
        } else if b == 45 || is_digit(b) {
            let start = i
            if b == 45 { i += 1 }
            if i >= n { return false }
            if s[i] == 48 {
                i += 1
            } else if is_digit(s[i]) {
                while i < n && is_digit(s[i]) { i += 1 }
            } else {
                return false
            }
            if i < n && s[i] == 46 {
                i += 1
                if i >= n || !is_digit(s[i]) { return false }
                while i < n && is_digit(s[i]) { i += 1 }
            }
            if i < n && (s[i] == 101 || s[i] == 69) {
                i += 1
                if i < n && (s[i] == 43 || s[i] == 45) { i += 1 }
                if i >= n || !is_digit(s[i]) { return false }
                while i < n && is_digit(s[i]) { i += 1 }
            }
            c[7] += 1
            c[11] += (i - start) as u64
        } else if b == 116 {
            if i + 4 > n || s[i + 1] != 114 || s[i + 2] != 117 || s[i + 3] != 101 { return false }
            c[8] += 1
            i += 4
        } else if b == 102 {
            if i + 5 > n || s[i + 1] != 97 || s[i + 2] != 108 || s[i + 3] != 115 || s[i + 4] != 101 { return false }
            c[9] += 1
            i += 5
        } else if b == 110 {
            if i + 4 > n || s[i + 1] != 117 || s[i + 2] != 108 || s[i + 3] != 108 { return false }
            c[10] += 1
            i += 4
        } else {
            return false
        }
    }
    true
}

fn main() -> u8 {
    var buf: [u8; >..] = []
    gen(&mut buf, (MB * 1048576) as usize)
    var c: [u64; 12] = [0; 12]
    var ok = true
    let t0 = clock.monotonic_ns()
    for _ in 0..REPS {
        if !tokenize(&buf, &mut c) { ok = false }
    }
    let t1 = clock.monotonic_ns()
    if !ok {
        stdio.out("json: a token is broken\n")
        return 1
    }
    var line: [u8; 256] = [0; 256]
    let k = fmt.write(&mut line, "json {} MB x {}: {} bytes, {{ {} }} {} [ {} ] {} : {} , {}\n", MB, REPS, buf.len(), c[0], c[1], c[2], c[3], c[4], c[5]).unwrap()
    stdio.out(&line[0..k])
    let k2 = fmt.write(&mut line, "strings {} numbers {} true {} false {} null {} token bytes {}\n", c[6], c[7], c[8], c[9], c[10], c[11]).unwrap()
    stdio.out(&line[0..k2])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
    0
}
