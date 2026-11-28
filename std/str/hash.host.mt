// std.str's hash on a host (docs/stacks.md §8.2): hash.mt's function, its
// words read with hal.host's mem_word at addr(s) plus an offset (a host is
// little-endian and its loads take any alignment, so one load is le64's
// eight bytes); no address passes the end of s, so the offsets wrap (`+%`)
// unchecked.
use hal.host

const K1: u64 = 11400714819323198485
const K2: u64 = 15485907386658061715

fn rotl(x: u64, n: u32) -> u64 { (x << n) | (x >> (64 - n)) }

// A hash of s's bytes for a table keyed by byte strings.
pub fn hash(s: &[u8]) -> u64 {
    let n = s.len()
    if n > 24 { return hash_long(s) }
    var h = n as u64 *% K1
    var w: u64 = 0
    if n > 0 {
        let p = host.addr(s)
        if n > 8 {
            var i: usize = 0
            while i < n -% 8 {
                h = rotl((h ^ host.mem_word(p +% i) as u64) *% K1, 29)
                i +%= 8
            }
            w = host.mem_word(p +% n -% 8) as u64
        } else if n >= 4 {
            w = host.mem_u32(p) as u64 | (host.mem_u32(p +% n -% 4) as u64) << 32
        } else {
            w = host.mem_u8(p) as u64 | (host.mem_u8(p +% (n >> 1)) as u64) << 8 | (host.mem_u8(p +% n -% 1) as u64) << 16
        }
    }
    h = (h ^ w) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
}

// hash of an s longer than 24 bytes, as hash.mt's.
fn hash_long(s: &[u8]) -> u64 {
    let n = s.len()
    let p = host.addr(s)
    var h = n as u64 *% K1
    var g = h ^ 0x9E3779B97F4A7C15
    var i: usize = 0
    while i < n -% 24 {
        h = rotl((h ^ host.mem_word(p +% i) as u64) *% K1, 29)
        g = rotl((g ^ host.mem_word(p +% i +% 8) as u64) *% K1, 29)
        i +%= 16
    }
    h = h ^ rotl(g, 31)
    while i < n -% 8 {
        h = rotl((h ^ host.mem_word(p +% i) as u64) *% K1, 29)
        i +%= 8
    }
    h = (h ^ host.mem_word(p +% n -% 8) as u64) *% K1
    h = (h ^ (h >> 32)) *% K2
    h ^ (h >> 32)
}
