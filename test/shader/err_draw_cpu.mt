// mote: check --host linux-aarch64 --shader-engine cpu_lanes
// The CPU-lanes engine runs compute stages only (docs/shader.md §12.6): a
// draw is refused at its call, naming the engine; a graphics stage that is
// never drawn costs nothing.

struct P gpu { pos: simd<f32, 4> }

shader s {
    storage ps: [P]

    vertex corner(id: u32, v: u32) -> Position {
        Position { clip: ps[id].pos }
    }

    fragment shade(pixel: simd<f32, 4>) -> simd<f32, 4> { pixel }
}

fn main() {
    var ps: [P; 4] = [P { pos: simd<f32, 4>.splat(0.0) }; 4]
    var sh = s.load()
    sh.bind(ps = &mut ps)
    sh.draw(corner, shade, instances = 4, vertices = 4) // error@+0: engine 'cpu_lanes' runs compute stages only: draw needs a GPU engine (a host whose CAPS.gpu is true, docs/shader.md §12.6)
}
