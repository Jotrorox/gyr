// mote: test --target rp2040
// A checked u8 add fused with its check (src/thumb_sel.c, fuse_check): the
// range test must not take the sum's register as its scratch. Before the
// fix `(first + p) & 31` below was tested by shifting the sum right by 8 in
// place, so every index came out 0 (found through hal.gpio.edge's handler
// on the full executor, docs/exec.md §14.5).
static var FIRST: u8 = 2
static var HIT: [u8; 32] = [0; 32]

fn mark8(first: u8, s: u32) {
    var p: u8 = 0
    while p < 8 {
        if (s >> (4 * p)) & 0xF != 0 {
            HIT[(first + p) & 31] = 1
        }
        p += 1
    }
}

#[test]
fn fused_add_keeps_its_sum() {
    mark8(FIRST, 0x400)    // p = 2: index 4
    assert(HIT[4] == 1)
    assert(HIT[0] == 0)
}
