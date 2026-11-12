// mote: size --stacks
// The packed shapes (docs/enums.md §2, §7): doc.pdf's Shape with the Goose
// README's 8-byte fields. In the variable mode a circle takes 9 bytes, a
// rectangle 17 and a dot 1, so the three take 27 bytes of the data stack
// (counted: each push writes its variant out), not 3 × 17 = 51 as the
// fixed mode would.
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

fn main() {
    var shapes: [Shape..; >..] = []
    shapes.push(Shape.Circle { r: 2 })
    shapes.push(Shape.Rect { w: 3, h: 4 })
    shapes.push(Shape.Dot)
    assert(shapes.byte_len() == 27)
    var circles: u8 = 0
    var rects: u8 = 0
    var dots: u8 = 0
    for s in &shapes {
        match s {
            Shape.Circle { r } => {
                assert(r == 2)
                circles += 1
            }
            Shape.Rect { w, h } => {
                assert(w == 3 && h == 4)
                rects += 1
            }
            Shape.Dot => {
                dots += 1
            }
        }
    }
    assert(circles == 1 && rects == 1 && dots == 1)
}
