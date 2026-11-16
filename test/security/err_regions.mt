// mote: size --mpu
// Nine regions for an MPU of eight (docs/security.md §4): table.mt's
// layout with three data stacks, whose guards split the RAM twice more.
// The error names the limit and every region the layout needs.
use hal.cpu

static var total: u32 = 0
static var other: u32 = 0

#[ram]
fn mix(x: u32) -> u32 { x *% 1664525 +% 1013904223 }

core 1 {
    loop {
        other = mix(other)
    }
}

fn main() -> never {
    var a: [u32; >..] = []
    var b: [u32; >..] = []
    var c: [u32; >..] = []
    for i in 0..9 {
        if i % 3 == 0 { a.push(mix(i)) } else if i % 3 == 1 { b.push(i) } else { c.push(i) }
    }
    total = a[2] +% b[1] +% c[0]
    loop { cpu.wfe() }
}
