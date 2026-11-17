// mote: size --mpu
// Nine PMP entries for rv32full's eight (docs/security.md §10): table.mt's
// layout with three data stacks, each guard an entry of its own, and the
// code in SRAM in two (the unit has no TOR). The error names the limit and
// what each row takes.
use hal.cpu

static var total: u32 = 0

#[ram]
fn mix(x: u32) -> u32 { x *% 1664525 +% 1013904223 }

#[ram]
fn fold(x: u32, y: u32) -> u32 { (x ^ (y >> 3)) *% 2654435761 +% (y << 7) }

fn main() -> never {
    var a: [u32; >..] = []
    var b: [u32; >..] = []
    var c: [u32; >..] = []
    for i in 0..9 {
        if i % 3 == 0 { a.push(fold(mix(i), i)) } else if i % 3 == 1 { b.push(i) } else { c.push(i) }
    }
    total = a[2] +% b[1] +% c[0]
    loop { cpu.cpu_sleep(false) }
}
