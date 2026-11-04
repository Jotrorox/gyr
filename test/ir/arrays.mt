// mote: ir --after lower --verify
// An array returned from a call is written straight into the caller's
// destination; indexing checks the index against the length (check_lt)
// unless the index is a constant in range; [v; N] is one fill; a
// [T; ..N] keeps its length in a prefix (len, set_len), and push on a
// full one gives None instead of trapping.
fn ramp() -> [u8; 4] { [1, 2, 3, 4] }
fn zeros() -> [u16; 16] { [0; 16] }

fn pick(i: usize) -> u8 {
    let a = ramp()
    a[i] +% a[3]
}

fn store(i: u8, v: u8) -> [u8; 4] {
    var a: [u8; 4] = ramp()
    a[i] = v
    a[0] = a[1]
    a
}

fn grid() -> [[u8; 2]; 3] { [[1, 2], [3, 4], [5, 6]] }

fn corner(g: &[[u8; 2]; 3], r: usize) -> u8 { g[r][1] }

fn queue() -> usize {
    var q: [u8; ..4] = [7]
    let full = q.push(8)
    let top: Option<u8> = q.pop()
    if q.is_empty() { return 0 }
    q.clear()
    q.len()
}

fn points() -> [(u8, u8); 2] { [(1, 2), (3, 4)] }
fn fill_pairs() -> [(u8, u8); 3] { [(0, 1); 3] }
