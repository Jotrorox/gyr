// std.str: text over byte arrays (doc.pdf, "Strings": no String type;
// [u8; >..] builds, [u8] stores, Str views). The builders append to a
// growing array of bytes on a data stack (docs/stacks.md §8), so they
// need a part with datastacks; the queries take any byte slice, in RAM or
// in flash. Nothing here declares a growing array of its own: each
// builder pushes onto its caller's, on its caller's stack.

// Appends the bytes of s.
pub fn push_bytes(buf: &mut [u8; >..], s: &[u8]) {
    for b in s { buf.push(b) }
}

// Appends v in decimal, without leading zeros ("0" for zero).
pub fn push_u32(buf: &mut [u8; >..], v: u32) {
    var digits: [u8; 10] = [0; 10]
    var n: usize = 0
    var x = v
    loop {
        digits[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        buf.push(digits[n])
    }
}

// Appends v in decimal, with a '-' when it is negative.
pub fn push_i32(buf: &mut [u8; >..], v: i32) {
    if v < 0 {
        buf.push(45)
        push_u32(buf, (0 -% v) as u32)
    } else {
        push_u32(buf, v as u32)
    }
}

// Appends the low `digits` hexadecimal digits of v, upper case, most
// significant first (at most 8).
pub fn push_hex(buf: &mut [u8; >..], v: u32, digits: u8) {
    var k = if digits > 8 { 8 } else { digits }
    while k > 0 {
        k -= 1
        let d = ((v >> (k * 4)) & 15) as u8
        buf.push(if d < 10 { 48 + d } else { 55 + d })
    }
}

// Appends `n` copies of byte b.
pub fn push_repeat(buf: &mut [u8; >..], b: u8, n: usize) {
    var i: usize = 0
    while i < n {
        buf.push(b)
        i += 1
    }
}

// Whether a and b hold the same bytes.
pub fn eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] { return false }
        i += 1
    }
    true
}

// Whether s starts with p.
pub fn starts_with(s: &[u8], p: &[u8]) -> bool {
    if p.len() > s.len() { return false }
    var i: usize = 0
    while i < p.len() {
        if s[i] != p[i] { return false }
        i += 1
    }
    true
}

// Whether s ends with p.
pub fn ends_with(s: &[u8], p: &[u8]) -> bool {
    if p.len() > s.len() { return false }
    let off = s.len() - p.len()
    var i: usize = 0
    while i < p.len() {
        if s[off + i] != p[i] { return false }
        i += 1
    }
    true
}

// The index of the first b in s.
pub fn find(s: &[u8], b: u8) -> Option<usize> {
    var i: usize = 0
    while i < s.len() {
        if s[i] == b { return Some(i) }
        i += 1
    }
    None
}

// How many times b occurs in s.
pub fn count(s: &[u8], b: u8) -> usize {
    var n: usize = 0
    for c in s {
        if c == b { n += 1 }
    }
    n
}

// The decimal number s spells, or None when it is empty, holds anything
// but digits, or does not fit a u32.
pub fn parse_u32(s: &[u8]) -> Option<u32> {
    if s.len() == 0 { return None }
    var v: u32 = 0
    for c in s {
        if c < 48 || c > 57 { return None }
        match v *? 10 {
            Some(m) => match m +? (c - 48) as u32 {
                Some(n) => { v = n }
                None => return None,
            },
            None => return None,
        }
    }
    Some(v)
}

// s without the spaces, tabs, carriage returns and newlines at its ends.
pub fn trim(s: &[u8]) -> &[u8] {
    var lo: usize = 0
    var hi = s.len()
    while lo < hi && blank(s[lo]) { lo += 1 }
    while hi > lo && blank(s[hi - 1]) { hi -= 1 }
    &s[lo..hi]
}

fn blank(c: u8) -> bool { c == 32 || c == 9 || c == 13 || c == 10 }
