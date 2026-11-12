// mote: ir --verify --target atmega328p --after reach
// Variable-mode enums in the IR (docs/enums.md §8, docs/ir.md §2): a
// sequential array keeps its type, and a byte offset goes through its
// bytes view (cast to [u8; ..N]); a push writes the variant at the length
// (set_tag, payload stores) and moves the length by its size, or tests the
// tag of a value it did not write out; a for loop walks the elements with
// next_variant up to the byte length; a payload name is the payload's
// address, written in place; a growing array's max = compares the byte
// length with max minus the variant's size.
enum Shape { Circle { r: u16 }, Rect { w: u16, h: u16 }, Dot }

fn widen(xs: &mut [Shape..; ..32]) {
    for s in xs {
        match s {
            Shape.Rect { w, h } => {
                w = h
            }
            _ => {}
        }
    }
}

fn add(xs: &mut [Shape..; ..32], s: Shape) -> bool {
    _ = xs.push(Shape.Circle { r: 1 })
    xs.push(s).is_some()
}

fn main() {
    var log: [Shape..; >..] = [] max = 8
    while log.byte_len() < 3 {
        log.push(Shape.Rect { w: 1, h: 2 })
    }
    var box: [Shape..; ..32] = []
    _ = add(&mut box, Shape.Dot)
    widen(&mut box)
}
