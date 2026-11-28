// mote: size --shader particles --host linux-aarch64 --shader-engine cpu_lanes
// mote size --shader (docs/shader.md §15): the particle step's kernel on
// the CPU-lanes engine, its bytes and instructions as the AArch64 backend
// laid it out, the bounds checks left in it, and the bytes of uniforms and
// storage a lane reads and writes per dispatch; the graphics stages are a
// GPU engine's.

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
