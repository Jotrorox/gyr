// mote: check --host macos-aarch64
// Structs by value across the AArch64 C ABI (docs/cabi.md §4.2), against
// test/hw/host/hfa.c: an aggregate of 1 to 4 floats or doubles (an HFA:
// CGSize, MTLClearColor) in consecutive v registers both ways, one over
// 16 bytes (MTLSize) by reference and returned through x8, one of 16
// (NSRange) in x registers, an HFA that no longer fits on the stack, and
// integers between. The shapes the Metal backend hands objc_msgSend
// (docs/gpu.md §10). Prints a line a call; exits 0 when all agree.
use fmt.sink
use os.stdio

struct Size2 c { w: f64, h: f64 }
struct Color4 c { r: f64, g: f64, b: f64, a: f64 }
struct F3 c { x: f32, y: f32, z: f32 }
struct Size3 c { w: u64, h: u64, d: u64 }
struct Pair c { a: u64, b: u64 }

extern "C" {
    fn hfa_area(s: Size2) -> f64
    fn hfa_scale(s: Size2, k: f64) -> Size2
    fn hfa_mix(a: Color4, b: Color4, t: f32) -> Color4
    fn hfa_dot3(a: F3, k: i32, b: F3) -> f32
    fn hfa_cross(a: F3, b: F3) -> F3
    fn hfa_volume(s: Size3, p: Pair) -> u64
    fn hfa_grow(s: Size3, by: u64) -> Size3
    fn hfa_spill(a: Color4, b: Color4, c: Size2, d: f64) -> f64
    fn hfa_mixed(i: i32, s: Size2, j: i64, v: F3) -> f64
}

fn main() -> u8 {
    var out = stdio.stdout()
    var bad: u32 = 0
    let a = hfa_area(Size2 { w: 3.5, h: -2.25 })
    let _ = sink.print(&mut out, "area {}\n", a)
    bad += if a == -7.875 { 0 } else { 1 }
    let s = hfa_scale(Size2 { w: 1.5, h: 2.5 }, 4.0)
    let _ = sink.print(&mut out, "scale {} {}\n", s.w, s.h)
    bad += if s.w == 6.0 && s.h == 10.0 { 0 } else { 1 }
    let m = hfa_mix(Color4 { r: 0.0, g: 1.0, b: 2.0, a: 3.0 }, Color4 { r: 4.0, g: 5.0, b: 6.0, a: 7.0 }, 0.5)
    let _ = sink.print(&mut out, "mix {} {} {} {}\n", m.r, m.g, m.b, m.a)
    bad += if m.r == 2.0 && m.g == 3.0 && m.b == 4.0 && m.a == 5.0 { 0 } else { 1 }
    let d = hfa_dot3(F3 { x: 1.0, y: 2.0, z: 3.0 }, 2, F3 { x: 4.0, y: 5.0, z: 6.0 })
    let _ = sink.print(&mut out, "dot3 {}\n", d)
    bad += if d == 64.0 { 0 } else { 1 }
    let c = hfa_cross(F3 { x: 1.0, y: 0.0, z: 0.0 }, F3 { x: 0.0, y: 1.0, z: 0.0 })
    let _ = sink.print(&mut out, "cross {} {} {}\n", c.x, c.y, c.z)
    bad += if c.x == 0.0 && c.y == 0.0 && c.z == 1.0 { 0 } else { 1 }
    let v = hfa_volume(Size3 { w: 2, h: 3, d: 4 }, Pair { a: 5, b: 6 })
    let _ = sink.print(&mut out, "volume {}\n", v)
    bad += if v == 5030 { 0 } else { 1 }
    let g = hfa_grow(Size3 { w: 1, h: 2, d: 3 }, 10)
    let _ = sink.print(&mut out, "grow {} {} {}\n", g.w, g.h, g.d)
    bad += if g.w == 11 && g.h == 22 && g.d == 33 { 0 } else { 1 }
    let p = hfa_spill(Color4 { r: 1.0, g: 1.0, b: 1.0, a: 1.0 }, Color4 { r: 2.0, g: 2.0, b: 2.0, a: 2.0 }, Size2 { w: 3.0, h: 4.0 }, 5.0)
    let _ = sink.print(&mut out, "spill {}\n", p)
    bad += if p == 5784.0 { 0 } else { 1 }
    let x = hfa_mixed(7, Size2 { w: 1.5, h: 0.5 }, -3, F3 { x: 0.25, y: 0.25, z: 0.5 })
    let _ = sink.print(&mut out, "mixed {}\n", x)
    bad += if x == 6.0 { 0 } else { 1 }
    if bad == 0 { 0 } else { 1 }
}
