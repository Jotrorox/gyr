// particles: integrate N particles for 200 steps of f32 vector math, then
// print the count and a checksum of the positions. A port of Goose's
// bench/goose/particles_scalar.goose at commit 1838de45 (the per-component
// form, the faster of Goose's two rows in its results.md); the vector update
// is written out component by component, as there.
//
// All the arithmetic is exact in binary32 -- positions are integers,
// velocities and gravity are multiples of 1/16, and the only multiply is by
// 0.5 -- so the checksum is bit-identical whatever the backend does.
//
// Representation: Goose's float3 (its vec module) is a struct of three f32
// here, V3; the particles are an array of structs on a data stack, as in
// Goose.
use os.stdio
use std.fmt

const N: u32 = 4000000 // BENCH_N
const STEPS: u32 = 200

struct V3 { x: f32, y: f32, z: f32 }

struct P { pos: V3, vel: V3 }

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn main() {
    var ps: [P; >..] = []
    var r: u64 = 12345
    for i in 0..N {
        r = xs_next(r)
        let px = xs_mod(r, 1024) as f32
        let py = xs_mod(r >> 12, 1024) as f32
        let pz = xs_mod(r >> 24, 1024) as f32
        let vx = (xs_mod(r >> 36, 256) - 128) as f32 / 16.0
        let vy = (xs_mod(r >> 44, 256) - 128) as f32 / 16.0
        let vz = (xs_mod(r >> 52, 256) - 128) as f32 / 16.0
        ps.push(P { pos: V3 { x: px, y: py, z: pz }, vel: V3 { x: vx, y: vy, z: vz } })
    }
    // `0.0 - y` as Goose writes it: a float literal on the left of an operator
    // takes no type from the right in Mote, so the zero is a typed local.
    let zero: f32 = 0.0
    for s in 0..STEPS {
        for i in 0..ps.len() {
            let p = &mut ps[i]
            p.vel.y = p.vel.y - 0.0625
            p.pos.x = p.pos.x + p.vel.x
            p.pos.y = p.pos.y + p.vel.y
            p.pos.z = p.pos.z + p.vel.z
            if p.pos.y < 0.0 {
                p.pos.y = zero - p.pos.y
                p.vel.y = zero - p.vel.y * 0.5
            }
        }
    }
    var total: i64 = 0
    for p in &ps {
        total += (p.pos.x * 16.0) as i64 + (p.pos.y * 16.0) as i64 + (p.pos.z * 16.0) as i64
    }
    print_i64(ps.len() as i64)
    print_i64(total)
}
