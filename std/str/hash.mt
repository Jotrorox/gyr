// std.str's hash, a file of its own so that a host has its own
// (hash.host.mt, docs/stacks.md §8.2). The function is Goose's std
// hash(u8[:]) (commit 1838de45), so a table ported from Goose probes as
// Goose's does: 8 bytes at a time, one multiply and a rotate per word but
// the last, which is the final 8 bytes (overlapping the words before) or,
// under 8, the bytes gathered into one word; the length is the seed, and
// the last word goes through two multiply-xorshift rounds. Keys longer
// than 24 bytes take two lanes of rounds (hash_long). The products wrap.

const K1: u64 = 11400714819323198485
const K2: u64 = 15485907386658061715

fn rotl(x: u64, n: u32) -> u64 { (x << n) | (x >> (64 - n)) }

// The 8 bytes of s from i, and the 4 bytes, little-endian.
fn le64(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 8]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24 | (c[4] as u64) << 32 | (c[5] as u64) << 40 | (c[6] as u64) << 48 | (c[7] as u64) << 56
}

fn le32(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 4]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24
}

// A hash of s's bytes for a table keyed by byte strings.
pub fn hash(s: &[u8]) -> u64 {
    let n = s.len()
    if n > 24 { return hash_long(s) }
    var h = n as u64 *% K1
    var w: u64 = 0
    if n > 8 {
        var i: usize = 0
        while i < n - 8 {
            h = rotl((h ^ le64(s, i)) *% K1, 29)
            i += 8
        }
        w = le64(s, n - 8)
    } else if n >= 4 {
        w = le32(s, 0) | le32(s, n - 4) << 32
    } else if n > 0 {
        w = s[0] as u64 | (s[n >> 1] as u64) << 8 | (s[n - 1] as u64) << 16
    }
    h = (h ^ w) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
}

// hash of an s longer than 24 bytes: the words before the last 24 bytes or
// fewer in two lanes of rounds (the even and the odd words of each 16
// bytes), the second folded into the first for the rest.
fn hash_long(s: &[u8]) -> u64 {
    let n = s.len()
    var h = n as u64 *% K1
    var g = h ^ 0x9E3779B97F4A7C15
    var i: usize = 0
    while i < n - 24 {
        h = rotl((h ^ le64(s, i)) *% K1, 29)
        g = rotl((g ^ le64(s, i + 8)) *% K1, 29)
        i += 16
    }
    h = h ^ rotl(g, 31)
    while i < n - 8 {
        h = rotl((h ^ le64(s, i)) *% K1, 29)
        i += 8
    }
    h = (h ^ le64(s, n - 8)) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
}
