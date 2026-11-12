// mote: check
// Phase 1's fixed point has + and - and comparisons; a product needs a
// rescale that it does not have yet (docs/bytes.md §4).
fn area(w: q<8, 8>, h: q<8, 8>) -> q<8, 8> {
    // error@+1: q<8,8> is fixed point: Phase 1 gives it + and - and comparisons, not '*'
    w * h
}
