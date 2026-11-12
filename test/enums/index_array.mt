// mote: check
// The index array the indexing error suggests (docs/enums.md §3): a
// sequential array is iterated, not indexed, so to reach its elements by
// number a program collects the references a for loop yields and indexes
// those. idx[i] is a &Shape.., read with match; with &mut references the
// elements are edited in place through it. Both arrays are locals of one
// block, so the references outlive nothing (docs/roots.md §3).
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

fn radius(s: &Shape..) -> q<32, 32> {
    match s {
        Shape.Circle { r } => r,
        _ => 0,
    }
}

fn main() {
    var shapes: [Shape..; ..64] = []
    var k: u8 = 0
    while k < 5 {
        if k % 2 == 0 {
            _ = shapes.push(Shape.Circle { r: 1 })
        } else {
            _ = shapes.push(Shape.Dot)
        }
        k += 1
    }
    assert(shapes.byte_len() == 9 + 1 + 9 + 1 + 9)
    var idx: [&Shape..; ..8] = []
    for s in &shapes {
        _ = idx.push(s)
    }
    assert(idx.len() == 5)
    assert(radius(idx[0]) == 1 && radius(idx[1]) == 0 && radius(idx[4]) == 1)
    var edit: [&mut Shape..; ..8] = []
    for s in &mut shapes {
        _ = edit.push(s)
    }
    match edit[2] {
        Shape.Circle { r } => {
            r = 7
        }
        _ => assert(false),
    }
    var n: u8 = 0
    var total: q<32, 32> = 0
    for s in &shapes {
        total += radius(s)
        n += 1
    }
    assert(n == 5 && total == 9)
}
