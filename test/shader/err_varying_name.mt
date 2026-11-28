// mote: check
// The type checker refuses a fragment stage taking a varying its vertex stage does not write (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    uniform frame: Frame
    storage items: [Item]

    compute run(id: u32) workgroup 64 {
        items[id].v = frame.k
    }

    vertex corner(id: u32, v: u32) -> Position {
        Position { clip: simd(0.0, 0.0, 0.0, 1.0), @color: simd(1.0, 1.0, 1.0, 1.0), @size: 2.0 }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }

    fragment shade3(color: simd<f32, 3>) -> simd<f32, 4> { simd(color, 1.0) }

    fragment shade_no(colour: simd<f32, 4>) -> simd<f32, 4> { colour }
}

fn main() {
    var sh = s.load()
    sh.draw(corner, shade_no, instances = 1, vertices = 4) // error@+0: fragment stage 'shade_no' takes varying 'colour', which vertex stage 'corner' does not write; it writes 'color', 'size'
}
