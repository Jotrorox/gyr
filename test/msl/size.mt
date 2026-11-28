// mote: size --shader particles --host macos-aarch64
// mote size --shader on the Metal engine (docs/shader.md §15, docs/gpu.md
// §10.3): each stage's part of the shader's one MSL source, its bytes,
// its lines ending in ';' and the bound checks of its storage accesses.
// doc.pdf's particle example, the reference program (docs/shader.md §1):
// a compute stage that steps every particle, a vertex stage that makes a
// quad of each, and a fragment stage that colours it. The dump shows the
// bindings' places, the gpu structs' std430 offsets, the varying and the
// typed lane AST of each stage, every splat the parser made written out.

use gpu

struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

shader particles {
    uniform frame: Frame
    storage ps:    [Particle]                 // read-write buffer, length from the binding

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]                        // lane-local copy
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        ps[id] = p
    }

    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        let offset = [simd(-1.0, -1.0), simd(1.0, -1.0), simd(-1.0, 1.0), simd(1.0, 1.0)][v]
        Position { clip: simd(p.pos + offset * 0.01, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }
}

fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    var sh = particles.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
