// mote: debug --dump --host linux-x86_64 --debugger gdb
// docs/debug.md §14.8: the DWARF of a small host program on Linux on
// x86-64 (small_*.mt: the other hosts): a bits register with its fields,
// an enum with payloads, a string view, a function's parameters and
// locals; test/debug/host.sh holds readelf's view of the same file.
use os.stdio

type Ctrl = bits(u32) { en: 1, mode: 3, _: 4, div: 8 }

enum Shape {
    Dot,
    Circle(u16),
    Rect { w: u8, h: u8 },
}

static var ctrl: Ctrl = 0x2a05
static var shape: Shape = Shape.Dot

fn area(s: &Shape) -> u32 {
    let k = match s {
        Shape.Dot => 0,
        Shape.Circle(r) => 3 * r as u32 * r as u32,
        Shape.Rect { w, h } => w as u32 * h as u32,
    }
    return k
}

fn count(text: &[u8], c: u8) -> u32 {
    var n: u32 = 0
    for b in text {
        if b == c {
            n += 1
        }
    }
    return n
}

fn main() {
    ctrl.mode = 6
    shape = Shape.Rect { w: 3, h: 4 }
    let path = "/temp"
    if area(&shape) + count(path, b't') > 10 && ctrl.mode == 6 {
        stdio.out(path)
    }
}
