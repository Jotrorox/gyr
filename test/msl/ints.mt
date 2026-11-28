// mote: check --shaders --host macos-aarch64
// The Metal Shading Language the Metal engine writes of Lane Mote's
// integer rules (docs/shader.md §7.1, §7.4; docs/gpu.md §10.2): / and % by
// 0 give 0 and a signed quotient by -1 the negation (mote_sdiv,
// mote_srem), a shift's count modulo 32, + * and - wrapping through the
// unsigned bits, abs of the minimum itself, f32 to i32 and u32 saturating
// with NaN 0 (mote_f2s, mote_f2u). test/hw/gpu/compute runs this shader on
// the GPU against the same rules in plain Mote; test/msl/fixtures.txt
// records the OS's compiler accepting it.

use gpu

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

async fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var cases = gpu.buffer<Case>(&dev, 64, gpu.Usage.Storage).unwrap()
    var sh = ints.load(&mut dev)
    sh.bind(cases = &mut cases)
    sh.dispatch(run, groups = 1)
    await sh.readback(&cases)
    cases.release()
    dev.close()
    0
}
