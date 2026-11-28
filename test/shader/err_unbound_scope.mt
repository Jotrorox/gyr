// mote: check
// A buffer bound in a block cannot outlive it: root inference refuses the
// bind (docs/shader.md §4, docs/roots.md S1).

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
    let f = Frame { k: 1.0, count: 4 }
    var sh = s.load()
    sh.bind(frame = &f)
    {
        var items: [Item; 4] = [Item { v: 0.0, n: 0 }; 4]
        sh.bind(items = &mut items) // error@+0: cannot store a reference to local 'items' in local 'sh', which outlives it
    }
    sh.dispatch(run, groups = 1)
}
