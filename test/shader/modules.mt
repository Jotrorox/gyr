// mote: check --shaders --host linux-aarch64 --shader-engine cpu_lanes
// Shaders across modules (docs/shader.md §13): a library module's shader,
// loaded here, gets its source as a file of its own module (<shader
// shapes.grow>); a shader of this module whose binding is another module's
// gpu struct gets a use of it before the engine's text.

use shapes

struct Counter gpu { n: u32 }

shader tally {
    storage dots: [shapes.Dot]
    storage cs: [Counter]

    compute run(id: u32) workgroup 4 {
        cs[id].n += 1
        dots[id].w += 1.0
    }
}

fn main() {
    var ds: [shapes.Dot; 4] = [shapes.Dot { p: simd<f32, 2>.splat(0.0), w: 1.0 }; 4]
    var cs: [Counter; 4] = [Counter { n: 0 }; 4]
    var g = shapes.grow.load()
    g.bind(dots = &mut ds)
    g.dispatch(run, groups = 1)
    var t = tally.load()
    t.bind(dots = &mut ds, cs = &mut cs)
    t.dispatch(run, groups = 1)
}
