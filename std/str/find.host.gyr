// std.str's byte search on a host (docs/stacks.md §8.2): a word of 8 bytes
// at a time. Each byte of the word XORed with b is zero where b is; of
// x = word ^ (b × 0x01…01), (x − 0x01…01) & ~x & 0x80…80 sets bit 7 of
// every byte that is zero, and spuriously only above one that is (the
// borrow), so its lowest set bit is the first match. The bit isolated
// (t & −t) is bit 8k + 7, and (t & −t) >> 7 times 0x0001020304050607 has k
// in its top byte, carry-free. A host is little-endian, so byte k of the
// word is s[i + k]. The last word overlaps the one before it, which held
// no b, as an extend copies (§8.1); under 8 bytes from `start` are searched
// a byte at a time (a word that reached back before `start` could hold a b
// there, and a spurious bit above it). A host's loads take any alignment
// and none passes the end of s, so the additions wrap (`+%`) unchecked.
use hal.host

const ONES: usize = 0x0101010101010101
const HIGHS: usize = 0x8080808080808080
const INDEX: usize = 0x0001020304050607

// The index of the first b in s.
pub fn find(s: &[u8], b: u8) -> Option<usize> { find_from(s, b, 0) }

// The index of the first b in s at or after start (None when start is at or
// past the end).
pub fn find_from(s: &[u8], b: u8, start: usize) -> Option<usize> {
    let i = index_from(s, b, start)
    if i < s.len() { Some(i) } else { None }
}

// find_from's index, or s.len() for none (no Option for a caller of its
// own module to unpack: Split's next).
fn index_from(s: &[u8], b: u8, start: usize) -> usize {
    let n = s.len()
    if start >= n { return n }
    if n -% start < 8 {
        var i = start
        while i < n {
            if s[i] == b { return i }
            i += 1
        }
        return n
    }
    let p = host.addr(s)
    let pat = b as usize *% ONES
    var i = start
    let last = n -% 8
    while i < last {
        let x = host.mem_word(p +% i) ^ pat
        let t = (x -% ONES) & ~x & HIGHS
        if t != 0 { return i +% (((t & (0 -% t)) >> 7) *% INDEX >> 56) }
        i +%= 8
    }
    let x = host.mem_word(p +% last) ^ pat
    let t = (x -% ONES) & ~x & HIGHS
    if t != 0 { return last +% (((t & (0 -% t)) >> 7) *% INDEX >> 56) }
    n
}
