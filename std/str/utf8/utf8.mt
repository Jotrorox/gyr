// str.utf8: UTF-8 over byte views (RFC 3629; docs/stacks.md §8.3). A
// valid sequence is the shortest encoding of a scalar value: not an
// overlong form, not a surrogate (U+D800..U+DFFF), not above U+10FFFF.
//
//     var it = utf8.chars(s)
//     while let Some(c) = it.next() { … }      // U+FFFD for each bad byte

// The length of the sequence lead starts (1 to 4), or 0 when no valid
// sequence starts with it.
pub fn len_of(lead: u8) -> usize {
    if lead < 0x80 {
        1
    } else if lead >= 0xC2 && lead <= 0xDF {
        2
    } else if lead >= 0xE0 && lead <= 0xEF {
        3
    } else if lead >= 0xF0 && lead <= 0xF4 {
        4
    } else {
        0
    }
}

fn cont(b: u8) -> bool { (b & 0xC0) == 0x80 }

// The scalar value at the start of s and its length in bytes, or None when
// s is empty or starts with no valid sequence.
pub fn decode(s: &[u8]) -> Option<(u32, usize)> {
    if s.len() == 0 { return None }
    let b0 = s[0]
    let n = len_of(b0)
    if n == 0 || s.len() < n { return None }
    if n == 1 { return Some((b0 as u32, 1)) }
    var i: usize = 1
    while i < n {
        if !cont(s[i]) { return None }
        i += 1
    }
    let b1 = s[1]
    // the second byte's range for the leads that have a narrower one
    if (b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0) ||
        (b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 >= 0x90) {
        return None
    }
    var cp = (b0 as u32) & (0x7F >> n)
    i = 1
    while i < n {
        cp = (cp << 6) | ((s[i] & 0x3F) as u32)
        i += 1
    }
    Some((cp, n))
}

// Whether s is all valid UTF-8.
pub fn valid(s: &[u8]) -> bool { valid_up_to(s) == s.len() }

// The length of s's longest valid prefix (the index of its first bad byte).
pub fn valid_up_to(s: &[u8]) -> usize {
    var i: usize = 0
    while i < s.len() {
        match decode(&s[i..s.len()]) {
            Some((_, n)) => { i += n }
            None => return i,
        }
    }
    i
}

// The number of scalar values in s, or None when s is not valid.
pub fn count(s: &[u8]) -> Option<usize> {
    var i: usize = 0
    var c: usize = 0
    while i < s.len() {
        match decode(&s[i..s.len()]) {
            Some((_, n)) => {
                i += n
                c += 1
            }
            None => return None,
        }
    }
    Some(c)
}

// The byte index of the k-th scalar value of a valid s (s.len() for k =
// count), or None past the end or at a bad byte.
pub fn index(s: &[u8], k: usize) -> Option<usize> {
    var i: usize = 0
    var c: usize = 0
    while c < k {
        match decode(&s[i..s.len()]) {
            Some((_, n)) => { i += n }
            None => return None,
        }
        c += 1
    }
    Some(i)
}

// Bytes of cp's encoding, 0 for no scalar value.
pub fn width(cp: u32) -> usize {
    if cp < 0x80 {
        1
    } else if cp < 0x800 {
        2
    } else if cp >= 0xD800 && cp <= 0xDFFF {
        0
    } else if cp < 0x10000 {
        3
    } else if cp <= 0x10FFFF {
        4
    } else {
        0
    }
}

// cp's encoding at the start of out, its length the result; None when cp
// is no scalar value or out is too short.
pub fn encode(cp: u32, out: &mut [u8]) -> Option<usize> {
    let n = width(cp)
    if n == 0 || out.len() < n { return None }
    if n == 1 {
        out[0] = cp as u8
        return Some(1)
    }
    var k = n
    var v = cp
    while k > 1 {
        k -= 1
        out[k] = 0x80 | ((v & 0x3F) as u8)
        v = v >> 6
    }
    let lead: u32 = if n == 2 { 0xC0 } else if n == 3 { 0xE0 } else { 0xF0 }
    out[0] = (lead | v) as u8
    Some(n)
}

// Appends cp's encoding; false (and nothing appended) for no scalar value.
pub fn push(buf: &mut [u8; >..], cp: u32) -> bool {
    var tmp: [u8; 4] = [0; 4]
    match encode(cp, &mut tmp) {
        Some(n) => {
            var i: usize = 0
            while i < n {
                buf.push(tmp[i])
                i += 1
            }
            true
        }
        None => false,
    }
}

// The scalar values of a view, one at a time.
pub struct Chars {
    s: &[u8],
    at: usize,
}

pub fn chars(s: &[u8]) -> Chars { Chars { s: s, at: 0 } }

// The next scalar value, U+FFFD for a byte that starts no valid sequence
// (which is skipped alone), or None at the end.
pub fn next(c: &mut Chars) -> Option<u32> {
    let s = c.s
    if c.at >= s.len() { return None }
    match decode(&s[c.at..s.len()]) {
        Some((cp, n)) => {
            c.at += n
            Some(cp)
        }
        None => {
            c.at += 1
            Some(0xFFFD)
        }
    }
}

// The byte index of the next value.
pub fn offset(c: &Chars) -> usize { c.at }
