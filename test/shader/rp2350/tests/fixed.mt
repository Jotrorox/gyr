// mote: check --target rp2350
// The particle step over q<8,8> lanes on the RP2350, in the simulator
// (docs/shader.md §12.5): the same body as doc.pdf's compute stage, its
// structs holding fixed point, on the CPU-lanes engine, against the step
// written in scalar Mote on the raw values (q<8,8> wraps on a lane; a
// product is (a × b) >> 8). Thirty dispatches of 100 particles, every raw
// value equal; the branch that resets a particle's velocity runs in some
// lanes of a pass and not in others.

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

fn raw(q: q<8, 8>) -> i32 {
    (q as i16) as i32
}

fn q88(r: i32) -> q<8, 8> {
    (r as i16) as q<8, 8>
}

fn wrap(x: i32) -> i32 {
    (x << 16) >> 16
}

fn mul(a: i32, b: i32) -> i32 {
    wrap((a *% b) >> 8)
}

// The step on raw values: the reference.
fn reference(ps: &mut [Particle], f: &Frame) {
    let dt = raw(f.dt)
    let gx = mul(raw(f.gravity.lane(0)), dt)
    let gy = mul(raw(f.gravity.lane(1)), dt)
    for i in 0..ps.len() {
        if (i as u32) >= f.count {
            continue
        }
        let p = ps[i]
        var vx = wrap(raw(p.vel.lane(0)) +% gx)
        var vy = wrap(raw(p.vel.lane(1)) +% gy)
        let px = wrap(raw(p.pos.lane(0)) +% mul(vx, dt))
        let py = wrap(raw(p.pos.lane(1)) +% mul(vy, dt))
        let life = wrap(raw(p.life) -% dt)
        if life < 128 {   // 0.5
            vx = mul(0, 64)       // 0.0 × 0.25
            vy = mul(0 - 2509, 64)   // -9.8 (rounded to -2509/256) × 0.25
        }
        ps[i] = Particle {
            pos: simd<q<8, 8>, 2>.from([q88(px), q88(py)]),
            vel: simd<q<8, 8>, 2>.from([q88(vx), q88(vy)]),
            life: q88(life),
            pad: q88(0),
        }
    }
}

fn fill(ps: &mut [Particle]) {
    var x: u32 = 777
    for i in 0..ps.len() {
        x = x *% 1103515245 +% 12345
        let a = ((x >> 9) % 4001) as i32 - 2000
        x = x *% 1103515245 +% 12345
        let b = ((x >> 9) % 2001) as i32 - 1000
        x = x *% 1103515245 +% 12345
        let c = ((x >> 9) % 1500) as i32
        ps[i] = Particle {
            pos: simd<q<8, 8>, 2>.from([q88(a), q88(b)]),
            vel: simd<q<8, 8>, 2>.from([q88(b / 3), q88(a / 5)]),
            life: q88(c),
            pad: q88(0),
        }
    }
}

fn same(a: &Particle, b: &Particle) -> bool {
    raw(a.pos.lane(0)) == raw(b.pos.lane(0)) && raw(a.pos.lane(1)) == raw(b.pos.lane(1)) &&
        raw(a.vel.lane(0)) == raw(b.vel.lane(0)) && raw(a.vel.lane(1)) == raw(b.vel.lane(1)) &&
        raw(a.life) == raw(b.life)
}

#[test]
fn fixed_step_matches_scalar_reference() {
    var lanes: [Particle; 100] = undefined
    fill(&mut lanes)
    var scalar = lanes
    let frame = Frame {
        dt: q88(4),   // 1/64
        pad: q88(0),
        gravity: simd<q<8, 8>, 2>.from([q88(13), q88(0 - 2509)]),
        count: 99,
    }
    var sh = fixed_particles.load()
    sh.bind(frame = &frame, ps = &mut lanes)
    for _ in 0..30 {
        sh.dispatch(step, groups = 2)
    }
    for _ in 0..30 {
        reference(&mut scalar, &frame)
    }
    for i in 0..100 {
        assert(same(&lanes[i], &scalar[i]))
    }
    var fresh: [Particle; 100] = undefined
    fill(&mut fresh)
    assert(same(&lanes[99], &fresh[99]))      // past the count: untouched
    assert(!same(&lanes[98], &fresh[98]))
}
