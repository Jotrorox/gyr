// mote: build --asm
// Multiplies by 3, 5 and 9 as leas (docs/x64.md §5), with opt = "speed":
// an element of 12 bytes (3 × 4) at a register index is `lea rdx, [i +
// i*2]` and the access's `[base + rdx*4 + disp]`, and of 20 bytes (5 × 4)
// `[i + i*4]` the same way, where an `imul` by the size was; and `x * 5`,
// `x * 9` a single lea. A walk down a list of 12-byte nodes by index.
use hal.host.{exit}

struct Node { v: i32, next: u32, w: u32 }

struct Wide { a: u32, b: u32, c: u32, d: u32, e: u32 }

fn walk(pool: &[Node; 8], start: u32) -> i32 {
    var s: i32 = 0
    var i = start
    while i != 0xffffffff {
        s = s +% pool[i].v
        i = pool[i].next
    }
    s
}

fn pick(ws: &[Wide; 4], k: usize) -> u32 { ws[k].c *% 5 +% ws[k].e *% 9 }

fn main() {
    var pool: [Node; 8] = [Node { v: 0, next: 0xffffffff, w: 0 }; 8]
    for i in 0..8 {
        pool[i].v = (i * 3) as i32
        pool[i].next = if i == 0 { 0xffffffff } else { (i - 1) as u32 }
    }
    var ws: [Wide; 4] = [Wide { a: 1, b: 2, c: 3, d: 4, e: 5 }; 4]
    ws[2].c = 7
    let r = walk(&pool, 7) +% pick(&ws, 2) as i32
    exit(r & 127)
}
