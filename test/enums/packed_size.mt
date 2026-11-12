// mote: size --sim
// The packed shapes in the image (docs/enums.md §2, §3): the three shapes
// fit a [Shape..; ..27] static, 28 bytes with its length, where the fixed
// mode's [Shape; 3] takes 72 (24 a value: the tag, then the payload at its
// 8-byte alignment); @Shape..sizes is next_variant's 3-byte size table
// (§8): 9, 17 and 1.
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

static var packed: [Shape..; ..27] = []
static var fixed: [Shape; 3] = [Shape.Dot, Shape.Dot, Shape.Dot]

fn main() {
    assert(packed.push(Shape.Circle { r: 2 }).is_some())
    assert(packed.push(Shape.Rect { w: 3, h: 4 }).is_some())
    assert(packed.push(Shape.Dot).is_some())
    assert(packed.push(Shape.Dot).is_none())
    assert(packed.byte_len() == 27)
    fixed[0] = Shape.Circle { r: 2 }
    fixed[1] = Shape.Rect { w: 3, h: 4 }
    var n: u8 = 0
    for _ in &packed {
        n += 1
    }
    assert(n == 3)
}
