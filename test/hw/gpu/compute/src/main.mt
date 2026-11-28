// mote: check --host macos-aarch64
// The particle step on the GPU against a scalar reference, bit for bit
// (docs/gpu.md §9, §10.6): doc.pdf's compute stage dispatched 100 times
// over 10 000 particles through the host's GPU engine (Metal on macOS, or
// Vulkan with --shader-engine spirv), then every particle's bytes compared
// with the same step written in plain Mote on the CPU. A lane's float
// arithmetic is not contracted on either engine (NoContraction in SPIR-V,
// a statement an operation and fp contract(off) in MSL), so the two agree
// exactly. Then Lane Mote's integer rules (docs/shader.md §7.1, §7.4) on
// the GPU against the same rules in plain Mote: / and % by 0 and a signed
// quotient by -1, shift counts taken modulo 32, wrapping + * and -, abs of
// the minimum, f32 to i32 and u32 saturating with NaN 0, over edge cases.
// A mismatch is the run's failure. Prints two lines.
use gpu
use gpu.{Buffer, Usage}
use hal.host
use fmt.sink
use os.stdio

struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

type V2 = simd<f32, 2>

shader particles {
    uniform frame: Frame
    storage ps:    [Particle]

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        ps[id] = p
    }
}

// An integer case: its operands, then what the lane computes of them.
struct Case gpu {
    a: i32, b: i32, u: u32, v: u32, f: f32,
    q: i32, r: i32, uq: u32, ur: u32, shl: i32, shr: i32, ushr: u32,
    fi: i32, fu: u32, sum: i32, prod: i32, neg: i32, ab: i32,
}

shader ints {
    storage cases: [Case]

    compute run(id: u32) workgroup 64 {
        if id >= cases.len() { return }
        var c = cases[id]
        c.q = c.a / c.b
        c.r = c.a % c.b
        c.uq = c.u / c.v
        c.ur = c.u % c.v
        c.shl = c.a << c.b
        c.shr = c.a >> c.b
        c.ushr = c.u >> c.v
        c.fi = c.f as i32
        c.fu = c.f as u32
        c.sum = c.a + c.b
        c.prod = c.a * c.b
        c.neg = -c.a
        c.ab = abs(c.a)
        cases[id] = c
    }
}

const N: u32 = 10000
const STEPS: u32 = 100

// The reference: the same step, one particle at a time, in f32.
fn step_ref(p: &mut Particle, f: &Frame) {
    let dt = V2.splat(f.dt)
    p.vel = p.vel + f.gravity * dt
    p.pos = p.pos + p.vel * dt
    p.life = p.life - f.dt
}

fn start(i: u32) -> Particle {
    var seed = i *% 2654435761 +% 12345
    seed = seed *% 1664525 +% 1013904223
    let a = (seed >> 8) as f32 / 16777216.0
    seed = seed *% 1664525 +% 1013904223
    let b = (seed >> 8) as f32 / 16777216.0
    let half: f32 = 0.5
    Particle { pos: V2.from([a - half, b - half]), vel: V2.from([b * 3.0, a * 7.0]), life: a + b }
}

// The same rules in plain Mote (docs/shader.md §7.1): no trap where a
// lane gives 0, counts modulo 32, wrapping, as saturating with NaN 0.
fn ints_ref(c: &mut Case) {
    c.q = if c.b == 0 { 0 } else if c.b == -1 { 0 -% c.a } else { c.a / c.b }
    c.r = if c.b == 0 || c.b == -1 { 0 } else { c.a % c.b }
    c.uq = if c.v == 0 { 0 } else { c.u / c.v }
    c.ur = if c.v == 0 { 0 } else { c.u % c.v }
    let n = (c.b & 31) as u32
    c.shl = ((c.a as u32) << n) as i32
    c.shr = c.a >> n
    c.ushr = c.u >> (c.v & 31)
    c.fi = c.f as i32
    c.fu = c.f as u32
    c.sum = c.a +% c.b
    c.prod = c.a *% c.b
    c.neg = 0 -% c.a
    c.ab = if c.a < 0 { 0 -% c.a } else { c.a }
}

const NI: u32 = 64

// Case i: edge operands, one of 8 a's by one of 8 b's, the float from a table.
fn ints_case(i: u32, fl: &[f32; 8]) -> Case {
    let as_: [i32; 8] = [0, 1, -1, 7, -7, 2147483647, -2147483648, 123456789]
    let bs: [i32; 8] = [0, 1, -1, 3, -3, 31, 32, -33]
    let a = as_[(i % 8) as usize]
    let b = bs[(i / 8) as usize]
    Case {
        a: a, b: b, u: a as u32, v: b as u32, f: fl[(i % 8) as usize],
        q: 0, r: 0, uq: 0, ur: 0, shl: 0, shr: 0, ushr: 0, fi: 0, fu: 0, sum: 0, prod: 0, neg: 0, ab: 0,
    }
}

fn same_case(a: &Case, b: &Case) -> bool {
    a.q == b.q && a.r == b.r && a.uq == b.uq && a.ur == b.ur && a.shl == b.shl && a.shr == b.shr &&
        a.ushr == b.ushr && a.fi == b.fi && a.fu == b.fu && a.sum == b.sum && a.prod == b.prod &&
        a.neg == b.neg && a.ab == b.ab
}

fn same(a: &Particle, b: &Particle) -> bool {
    let x = a.pos.to_array()
    let y = b.pos.to_array()
    let u = a.vel.to_array()
    let v = b.vel.to_array()
    x[0] == y[0] && x[1] == y[1] && u[0] == v[0] && u[1] == v[1] && a.life == b.life
}

async fn main() -> u8 {
    var out = stdio.stdout()
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => {
            let _ = sink.print(&mut out, "compute: no GPU device\n")
            host.end(2)
        }
    }
    var buf: Buffer<Particle> = gpu.buffer<Particle>(&dev, N as usize, Usage.Storage).unwrap()
    for i in 0..N {
        buf.set(i as usize, &start(i))
    }
    let frame = Frame { dt: 0.016, gravity: V2.from([0.0, -9.8]), count: N }
    var sh = particles.load(&mut dev)
    for _ in 0..STEPS {
        sh.bind(frame = &frame, ps = &mut buf)
        sh.dispatch(step, groups = N / 64 + 1)
    }
    await sh.readback(&buf)
    var bad: u32 = 0
    var got = start(0)
    for i in 0..N {
        var r = start(i)
        for _ in 0..STEPS {
            step_ref(&mut r, &frame)
        }
        buf.get(i as usize, &mut got)
        if !same(&got, &r) {
            bad += 1
        }
    }
    let _ = sink.print(&mut out, "compute: {} particles x {} steps on the GPU, {} differ from the CPU's\n", N, STEPS, bad)
    buf.release()
    // the integer rules
    let z: f32 = 0.0
    let one: f32 = 1.0
    let fl: [f32; 8] = [z / z, one / z, z - one / z, 3000000000.0, -3000000000.0, -0.75, 2147483520.0, 4294967040.0]
    var cases: Buffer<Case> = gpu.buffer<Case>(&dev, NI as usize, Usage.Storage).unwrap()
    for i in 0..NI {
        cases.set(i as usize, &ints_case(i, &fl))
    }
    var si = ints.load(&mut dev)
    si.bind(cases = &mut cases)
    si.dispatch(run, groups = 1)
    await si.readback(&cases)
    var ibad: u32 = 0
    var gc = ints_case(0, &fl)
    for i in 0..NI {
        var r = ints_case(i, &fl)
        ints_ref(&mut r)
        cases.get(i as usize, &mut gc)
        if !same_case(&gc, &r) {
            if ibad < 4 {
                let _ = sink.print(&mut out, "compute: case {}: a {} b {} f {}\n", i, r.a, r.b, r.f)
                let _ = sink.print(&mut out, "  gpu q {} r {} uq {} ur {} shl {} shr {} ushr {} fi {} fu {} sum {} prod {} neg {} abs {}\n", gc.q, gc.r, gc.uq, gc.ur, gc.shl, gc.shr, gc.ushr, gc.fi, gc.fu, gc.sum, gc.prod, gc.neg, gc.ab)
                let _ = sink.print(&mut out, "  cpu q {} r {} uq {} ur {} shl {} shr {} ushr {} fi {} fu {} sum {} prod {} neg {} abs {}\n", r.q, r.r, r.uq, r.ur, r.shl, r.shr, r.ushr, r.fi, r.fu, r.sum, r.prod, r.neg, r.ab)
            }
            ibad += 1
        }
    }
    let _ = sink.print(&mut out, "compute: {} integer cases (/ % by 0 and -1, shifts, wrapping, f32 to i32 and u32) on the GPU, {} differ from the CPU's\n", NI, ibad)
    cases.release()
    dev.close()
    // async main's result is not the process's status (docs/exec.md §16)
    if bad != 0 || ibad != 0 {
        host.end(1)
    }
    0
}
