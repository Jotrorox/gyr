// mote: check --shaders --host linux-aarch64 --shader-engine cpu_lanes
// The particle step's lane AST and the Mote source the CPU-lanes engine makes
// of it (docs/shader.md §13), on a host without a GPU: the handle's struct
// and functions, and the kernel over simd<T, 4> lanes, which the program
// compiles in its second pass.

struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

shader particles {
    uniform frame: Frame
    storage ps: [Particle]

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        ps[id] = p
    }

    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        Position { clip: simd(p.pos, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }
}

fn main() {
    var ps: [Particle; 256] = [Particle { pos: simd<f32, 2>.splat(0.0), vel: simd<f32, 2>.splat(1.0), life: 1.0 }; 256]
    let frame = Frame { dt: 0.016, gravity: simd<f32, 2>.from([0.0, -9.8]), count: 256 }
    var sh = particles.load()
    sh.bind(frame = &frame, ps = &mut ps)
    sh.dispatch(step, groups = 4)
}
