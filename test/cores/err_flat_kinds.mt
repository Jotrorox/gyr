// mote: check
// Flatness at every kind of type (docs/cores.md §4): each shared static
// below names the first part of its element that cannot cross; the last
// two are flat (an enum with payloads, nested arrays of structs, an
// Option, a tuple).
use sync.Spsc

enum Shape {
    Dot,
    Line(u8, u8),
    Named { id: u16, text: &[u8] },
}

struct Cell {
    v: Atomic<u32>,
}

affine struct Token {
    id: u8,
}

enum Ok {
    Off,
    Level(u8),
}

struct Deep {
    rows: [[Ok; 2]; 3],
    maybe: Option<u16>,
}

// error@+1: 'a' crosses cores, and what crosses must be flat, with no reference at any depth: (u8, &u32).1 is a reference (docs/cores.md §4)
static a: shared Spsc<(u8, &u32), 2> = Spsc.new()
// error@+1: 'b' crosses cores, and what crosses must be flat, with no reference at any depth: Option<&u8> is a reference (docs/cores.md §4)
static b: shared Spsc<Option<&u8>, 2> = Spsc.new()
// error@+1: 'c' crosses cores, and what crosses must be flat, with no reference at any depth: Result<u8, &u8> is a reference (docs/cores.md §4)
static c: shared Spsc<Result<u8, &u8>, 2> = Spsc.new()
// error@+1: 'd' crosses cores, and what crosses must be flat, with no reference at any depth: Shape.Named is a reference (docs/cores.md §4)
static d: shared Spsc<Shape, 2> = Spsc.new()
// error@+1: 'e' crosses cores, and what crosses must be flat, with no reference at any depth: fn(u8) is a function value (docs/cores.md §4)
static e: shared Spsc<fn(u8), 2> = Spsc.new()
// error@+1: 'f' crosses cores, and what crosses must be flat, with no reference at any depth: Cell.v is a cell or pool (docs/cores.md §4)
static f: shared Spsc<Cell, 2> = Spsc.new()
// error@+1: 'g' crosses cores, and what crosses must be flat, with no reference at any depth: Token is an affine value (a resource of one program) (docs/cores.md §4)
static g: shared Spsc<Token, 2> = Spsc.new()
static h: shared Spsc<Deep, 2> = Spsc.new()
static i: shared Spsc<(Ok, [u8; 4]), 2> = Spsc.new()

fn main() -> never {
    loop {}
}
