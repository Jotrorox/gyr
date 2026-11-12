// mote: check --layout
// The packed shapes' layouts (docs/enums.md §2): doc.pdf's Shape with the
// Goose README's 8-byte fields. The fixed mode keeps room for the largest
// payload at its alignment, 24 bytes a value (17 even if it were packed);
// the variable mode stores each value at its variant's size: 9, 17 and 1.
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

fn count(xs: &[Shape..]) -> u8 {
    var n: u8 = 0
    for _ in xs {
        n += 1
    }
    n
}
