// mote: check --host macos-aarch64
// The particle step on the GPU against a scalar reference, bit for bit
// (docs/gpu.md §9): doc.pdf's compute stage dispatched 100 times over
// 10 000 particles through the Vulkan engine, then every particle's bytes
// compared with the same step written in plain Mote on the CPU. The lane's
// float arithmetic is NoContraction in SPIR-V (no fused multiply-add), so
// the two agree exactly; a mismatch is the run's failure. Prints one line.
use gpu
use gpu.{Buffer, Usage}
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
            let _ = sink.print(&mut out, "compute: no Vulkan device\n")
            return 2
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
    dev.close()
    if bad == 0 { 0 } else { 1 }
}
