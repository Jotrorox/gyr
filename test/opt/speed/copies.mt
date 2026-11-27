// mote: ir --verify --after speed
// What a loop no longer reads from memory (docs/host.md §17): an element
// copied to a slot to read its fields is read in place (pass_copyfwd); a
// push's length is read once before the loop, each push setting the
// register its reads become (pass_promote); `pool.len() - 1` after a
// push is the stored length less one; and `&s[i..i + 8]`'s length is 8,
// so its eight checks go (pass_fold_sums, docs/passes.md §5).
struct Big { a: [f32; 10], x: f32, y: f32 }

static var BUF: [u8; 64] = [1; 64]

fn le64(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 8]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24 |
        (c[4] as u64) << 32 | (c[5] as u64) << 40 | (c[6] as u64) << 48 | (c[7] as u64) << 56
}

fn main() -> u8 {
    var pool: [Big; >..] = []
    var last: usize = 0
    for i in 0..100 {
        pool.push(Big { a: [0.0; 10], x: 1.0, y: 2.0 })
        last = pool.len() - 1
    }
    var t: i64 = 0
    for n in &pool { t += (n.x + n.y) as i64 }
    var h: u64 = 0
    for i in 0..56 { h ^= le64(&BUF, i) }
    (t as u64 + last as u64 + h) as u8
}
