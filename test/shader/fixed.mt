// mote: check --shaders
// The particle step over q<8,8> lanes (docs/shader.md §7.1, §12.5): the
// same body as the reference program's compute stage, its structs holding
// fixed point, so the lane AST's literals are q<8,8> raw values (0.5 is
// 128, -9.8 rounds to -2509) and its arithmetic is fixed point.

struct Particle gpu { pos: simd<q<8, 8>, 2>, vel: simd<q<8, 8>, 2>, life: q<8, 8>, pad: q<8, 8> }
struct Frame gpu { dt: q<8, 8>, pad: q<8, 8>, gravity: simd<q<8, 8>, 2>, count: u32 }

shader fixed_particles {
    uniform frame: Frame
    storage ps: [Particle]

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        if p.life < 0.5 {
            p.vel = simd(0.0, -9.8) * 0.25
        }
        ps[id] = p
    }
}

fn main() {}
