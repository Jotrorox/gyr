// mote: debug --dump --host linux-aarch64 --debugger gdb
// docs/debug.md §14.8: the DWARF of a small host program: the kinds of
// type its statics and locals hold (a bits register with its fields, an
// enum with payloads, a pool and a link into it, a capped array, a string
// view, an Option, a Result, q<8,8>), a function's variables in registers
// and in its frame, and an async fn's state with its await chain.
use hal.timer
use os.stdio

type Ctrl = bits(u32) { en: 1, mode: 3, _: 4, div: 8 }

struct Node {
    key: i16,
    next: ?&<u8 in pool> Node,
}

enum Shape {
    Dot,
    Circle(u16),
    Rect { w: u8, h: u8 },
}

static var ctrl: Ctrl = 0x2a05
static pool: Pool(Node, 4) = Pool.new()
static var shape: Shape = Shape.Dot
static var name: [u8; ..8] = []
static var temp: q<8, 8> = 21.5
static var found: ?u16 = None

fn area(s: &Shape) -> u32 {
    let k = match s {
        Shape.Dot => 0,
        Shape.Circle(r) => 3 * r as u32 * r as u32,
        Shape.Rect { w, h } => w as u32 * h as u32,
    }
    return k
}

fn parse(text: &[u8]) -> Result<u16, u8> {
    var v: u16 = 0
    for c in text {
        if c < b'0' || c > b'9' {
            return Err(c)
        }
        v = v * 10 + (c - b'0') as u16
    }
    return Ok(v)
}

async fn tick(n: u32) -> u32 {
    var total: u32 = 0
    var i: u32 = 0
    while i < n {
        await timer.after(1.ms())
        total += i
        i += 1
    }
    return total
}

async fn main() {
    let a = pool.push(Node { key: 7, next: None })
    pool.push(Node { key: 9, next: Some(a) })
    ctrl.mode = 6
    shape = Shape.Rect { w: 3, h: 4 }
    name.push(b'm')
    temp = 22.25
    found = parse("42").ok()
    let t = await tick(3)
    if area(&shape) + t > 10 && ctrl.mode == 6 {
        stdio.out("ok\n")
    }
}
