// mote: check
// The particle step of doc.pdf's example on the CPU-lanes engine, under
// mote test with no GPU (docs/shader.md §12): sixty dispatches of the
// compute stage against the same step written in scalar Mote, every
// particle's every component equal to the last bit (docs/shader.md §12.4).
// The count, 997, is no multiple of the lanes or the workgroup, so the last
// pass runs with lanes off, and the 1024 invocations of 16 workgroups
// cover more than the buffer's 1000 particles.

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

// The step in scalar Mote: the reference.
fn reference(ps: &mut [Particle], frame: &Frame) {
    var i: u32 = 0
    while i < 1024 {
        if i < frame.count {
            var p = ps[i as usize]
            p.vel += frame.gravity * frame.dt
            p.pos += p.vel * frame.dt
            p.life -= frame.dt
            ps[i as usize] = p
        }
        i += 1
    }
}

// Particles from a linear congruential sequence: positions, velocities and
// lives of different signs and magnitudes.
fn fill(ps: &mut [Particle]) {
    var x: u32 = 12345
    for i in 0..ps.len() {
        x = x *% 1103515245 +% 12345
        let a = ((x >> 8) % 20001) as f32 / 1000.0 - 10.0
        x = x *% 1103515245 +% 12345
        let b = ((x >> 8) % 20001) as f32 / 7.0 - 1428.0
        x = x *% 1103515245 +% 12345
        let c = ((x >> 8) % 3001) as f32 / 100.0
        ps[i] = Particle {
            pos: simd<f32, 2>.from([a, b]),
            vel: simd<f32, 2>.from([b / 100.0, a * 3.0]),
            life: c,
        }
    }
}

// The same bits: equal, and a zero of the same sign (no NaN arises here).
fn same(a: f32, b: f32) -> bool {
    let one: f32 = 1.0
    a == b && (a != 0.0 || one / a == one / b)
}

fn same_particle(a: &Particle, b: &Particle) -> bool {
    same(a.pos.lane(0), b.pos.lane(0)) && same(a.pos.lane(1), b.pos.lane(1)) &&
        same(a.vel.lane(0), b.vel.lane(0)) && same(a.vel.lane(1), b.vel.lane(1)) &&
        same(a.life, b.life)
}

#[test]
fn step_matches_scalar_reference() {
    var lanes: [Particle; 1000] = undefined
    fill(&mut lanes)
    var scalar = lanes
    let frame = Frame { dt: 0.016, gravity: simd<f32, 2>.from([0.0, -9.8]), count: 997 }
    var sh = particles.load()
    sh.bind(frame = &frame, ps = &mut lanes)
    for _ in 0..60 {
        sh.dispatch(step, groups = 1000 / 64 + 1)
    }
    sh.submit()
    sh.readback(&lanes).block()
    for _ in 0..60 {
        reference(&mut scalar, &frame)
    }
    for i in 0..1000 {
        assert(same_particle(&lanes[i], &scalar[i]))
    }
    // the particles past the count are not touched
    var untouched = lanes
    fill(&mut untouched)
    assert(same_particle(&lanes[999], &untouched[999]))
    assert(!same_particle(&lanes[996], &untouched[996]))
}

#[test]
fn one_step_by_hand() {
    var ps: [Particle; 4] = [Particle { pos: simd<f32, 2>.from([1.0, 2.0]), vel: simd<f32, 2>.from([0.5, 0.25]), life: 1.0 }; 4]
    let frame = Frame { dt: 0.5, gravity: simd<f32, 2>.from([0.0, -2.0]), count: 4 }
    var sh = particles.load()
    sh.bind(frame = &frame, ps = &mut ps)
    sh.dispatch(step, groups = 1)
    // vel = (0.5, 0.25) + (0, -2) * 0.5 = (0.5, -0.75); pos = (1, 2) + vel * 0.5 = (1.25, 1.625)
    assert(ps[3].vel.lane(0) == 0.5 && ps[3].vel.lane(1) == -0.75)
    assert(ps[3].pos.lane(0) == 1.25 && ps[3].pos.lane(1) == 1.625)
    assert(ps[3].life == 0.5)
}
