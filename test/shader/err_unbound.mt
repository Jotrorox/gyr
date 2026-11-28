// mote: check
// The type checker refuses a dispatch before every binding it uses is bound (docs/shader.md §3, §4).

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
    var items: [Item; 4] = [Item { v: 0.0, n: 0 }; 4]
    var sh = s.load()
    sh.bind(frame = &f)
    if f.count > 2 {
        sh.bind(items = &mut items)
    }
    sh.dispatch(run, groups = 1) // error@+0: dispatch of 'run' needs binding 'items' of shader 's', which is not bound on every path to here (bind it first: sh.bind(items = …))
}
