// mote: check
// What a sequential array refuses (docs/enums.md §3, §5): an element
// count, pop, a slice, a whole value written over an element, a borrow
// of a packed payload field that may be unaligned (also as a method's
// receiver), a write through a & reference, a literal element that does
// not write its variant out, a literal larger than the capacity,
// operators on a value.
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

fn take(r: &q<32, 32>) -> q<32, 32> {
    r
}

fn main() {
    let some = Shape.Dot
    // error@+1: an element of a sequential array's literal is a variant written out (as in Shape.Circle); push other values
    var shapes: [Shape..; ..64] = [Shape.Dot, some]
    // error@+1: the elements take 18 bytes but [Shape..; ..10] holds at most 10
    var small: [Shape..; ..10] = [Shape.Circle { r: 1 }, Shape.Circle { r: 2 }]
    // error@+1: a sequential array of Shape.. counts bytes, not elements: count them in a for loop, or take byte_len()
    let n = shapes.len()
    // error@+1: a sequential array cannot pop: the size of its last element is not stored; clear() it, or keep the fixed mode, [Shape; ..N]
    _ = shapes.pop()
    // error@+1: cannot index [Shape..; ..64]: a sequential array's elements differ in size, so it is iterated, not indexed; build an index array of references while iterating (var idx: [&Shape..; ..N] = []; for s in &shapes { idx.push(s) }) and index that
    let part = &shapes[0..9]
    for s in &mut shapes {
        // error@+1: a variable-mode value never changes variant: write its payload fields in place (match s { Shape.V { f } => f = … })
        s = Shape.Dot
        match s {
            Shape.Circle { r } => {
                // error@+1: cannot borrow payload field 'r' (q<32,32>): a payload is packed, so it may be unaligned; copy it out, or give the field a type of alignment 1
                _ = take(&r)
            }
            _ => {}
        }
    }
    for s in &shapes {
        match s {
            Shape.Circle { r } => {
                // error@+1: cannot assign to payload field 'r': it is reached through a & reference; match on a &mut
                r = 1
            }
            _ => {}
        }
        for t in &shapes {
            // error@+1: a variable-mode value has no operators: match it
            if s == t {
                return
            }
        }
    }
}

struct V { a: u32, b: u32 }
enum Item { Vec(V), Gap }

fn total(w: &V) -> u32 {
    w.a + w.b
}

fn sum() -> u32 {
    var items: [Item..; ..16] = [Item.Vec(V { a: 1, b: 2 })]
    var t: u32 = 0
    for it in &items {
        match it {
            Item.Vec(v) => {
                t += v.a
                // error@+1: cannot borrow payload field 'v' (V): a payload is packed, so it may be unaligned; copy it out, or give the field a type of alignment 1
                t += v.total()
            }
            Item.Gap => {}
        }
    }
    t
}
