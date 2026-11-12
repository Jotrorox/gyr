// mote: check
// match on a reference into a sequential array (docs/enums.md §5): names
// bound to payload fields are the fields, of the fields' types, written
// in place through a &mut; a name inside a nested pattern is a copy;
// coverage is checked as on the fixed mode.
enum Pos { At(u8, u8), Nowhere }
enum Item { Box { w: u16, h: u16 }, Mark(Pos), Gap }

fn grow(it: &mut Item..) {
    match it {
        Item.Box { w, h } => {
            w += 1
            h = w
        }
        Item.Mark(Pos.At(x, _)) => {
            let copy: u8 = x
        }
        Item.Mark(Pos.Nowhere) | Item.Gap => {}
    }
}

fn area(it: &Item..) -> u16 {
    match it {
        Item.Box { w, h } => w * h,
        _ => 0,
    }
}

fn main() {
    var items: [Item..; >..] = [Item.Gap, Item.Box { w: 1, h: 2 }]
    for it in &mut items {
        grow(it)
    }
    var total: u16 = 0
    for it in &items {
        total += area(it)
    }
}
