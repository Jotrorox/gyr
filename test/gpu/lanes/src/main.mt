// mote: check --host macos-aarch64
// Every part of Lane Mote on the program's shader engine (docs/gpu.md
// §10.9): the same program built with --shader-engine msl (Metal),
// spirv (Vulkan through MoltenVK) and cpu_lanes (the CPU-lanes engine,
// its buffers std.gpu's in the process's memory, docs/gpu.md §11), each
// run printing every result, and test/gpu/run.sh holding each engine's
// lines to test/gpu/expected/lanes.txt, the CPU-lanes engine's: bit for
// bit (`exact`), within N ulps (`ulp N`: sqrt and what divides by it,
// whose CPU runtime is within an ulp, docs/shader.md §12.2), within E
// (`abs E`: sin and cos, Cephes' on the CPU within 2^-22), or the
// engine's own (`device`: the subgroup's size). A NaN prints as nan
// (its payload and sign are no part of Lane Mote's semantics), a float
// otherwise as its bits, in decimal.
//
// Four shaders, loaded together on one device, over nine buffers:
// - arith: f32, i32, u32 and bool arithmetic and comparisons over edge
//   values (zeros of both signs, a subnormal, the largest, infinities, a
//   NaN, the least i32, 0 and -1 divisors, shift counts past 31), the
//   conversions, simd<T, 2..4> with swizzles and splats, mat<f32, 2, 2>
//   and mat<f32, 4, 4> products (by a vector, a matrix, an f32), a matrix
//   built and its column read, every intrinsic of docs/shader.md §7.5 but
//   the texture and synchronising ones, a uniform, a push block, a
//   read-only storage buffer and its len();
// - flow: if / else if / else whose condition differs between lanes, a
//   bounded for with break and continue, a for with a varying bound, a
//   match with several values to an arm, a return in some lanes, a
//   lane-local array read and written at a varying index, a struct built
//   and copied;
// - sync: atomic_add on u32 and i32 fields (their sums are the same in any
//   order), barrier (an invocation reads its mirror's write), local_id,
//   workgroup_id, subgroup_sum of an integer (each subgroup's sum checked
//   here against the subgroup's size, which is the engine's);
// - vecs: storage buffers of simd<f32, 4> and simd<u32, 2> elements.
use gpu
use gpu.{Buffer, Usage}
use hal.host
use fmt.sink
use fmt.float
use os.stdio

struct In gpu {
    a: f32, b: f32, i: i32, j: i32, u: u32, v: u32,
    p: simd<f32, 4>, q: simd<f32, 2>, w: simd<i32, 4>, z: simd<u32, 2>,
}
struct Cfg gpu { n: u32, s: f32, m4: [simd<f32, 4>; 4], m2: [simd<f32, 2>; 2] }
struct Push gpu { k: i32, t: f32 }

shader floats {
    uniform cfg: Cfg
    push pk: Push
    storage xs: &[In]
    storage fo: [f32]

    compute run(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let u = x.u
        let p = x.p
        let q = x.q
        let w = x.w
        let f = id * 64
        fo[f + 0] = a + b
        fo[f + 1] = a - b
        fo[f + 2] = a * b
        fo[f + 3] = a / b
        fo[f + 4] = -a
        fo[f + 5] = a * b + pk.t
        fo[f + 6] = mix(a, b, 0.25)
        fo[f + 7] = floor(a)
        fo[f + 8] = abs(a)
        fo[f + 9] = min(a, b)
        fo[f + 10] = max(a, b)
        fo[f + 11] = clamp(a, -1.0, 1.0)
        fo[f + 12] = i as f32
        fo[f + 13] = u as f32
        fo[f + 14] = a * b - a * cfg.s
        fo[f + 15] = sqrt(abs(a))
    }

    compute run1(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let u = x.u
        let p = x.p
        let q = x.q
        let w = x.w
        let f = id * 64
        fo[f + 16] = sin(q.x)
        fo[f + 17] = cos(q.x)
        fo[f + 18] = dot(p, p.wzyx)
        fo[f + 19] = length(p)
        let nz = normalize(p)
        fo[f + 20] = nz.x
        fo[f + 21] = nz.y
        fo[f + 22] = nz.z
        fo[f + 23] = nz.w
        let cr = cross(p.xyz, p.yzx)
        fo[f + 24] = cr.x
        fo[f + 25] = cr.y
        fo[f + 26] = cr.z
    }

    compute run2(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let u = x.u
        let p = x.p
        let q = x.q
        let w = x.w
        let f = id * 64
        let mv = cfg.m4 * p
        fo[f + 27] = mv.x
        fo[f + 28] = mv.y
        fo[f + 29] = mv.z
        fo[f + 30] = mv.w
        let m2q = cfg.m2 * q
        fo[f + 31] = m2q.x
        fo[f + 32] = m2q.y
        let mm = cfg.m4 * cfg.m4 * p
        fo[f + 33] = mm.x
        fo[f + 34] = mm.y
        fo[f + 35] = mm.z
        fo[f + 36] = mm.w
        let ms = cfg.m2 * cfg.s * q
        fo[f + 37] = ms.x
        fo[f + 38] = ms.y
    }

    compute run3(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let u = x.u
        let p = x.p
        let q = x.q
        let w = x.w
        let f = id * 64
        let mx = mix(p, p.yzwx, simd(0.0, 0.25, 0.5, 1.0))
        fo[f + 39] = mx.x
        fo[f + 40] = mx.y
        fo[f + 41] = mx.z
        fo[f + 42] = mx.w
        let cl = clamp(p, -1.0, 1.0)
        fo[f + 43] = cl.x
        fo[f + 44] = cl.y
        fo[f + 45] = cl.z
        fo[f + 46] = cl.w
        fo[f + 47] = floor(q.y)
        let mxp = max(p, p.wzyx)
        fo[f + 48] = mxp.x
        fo[f + 49] = mxp.y
        fo[f + 50] = mxp.z
        fo[f + 51] = mxp.w
    }

    compute run4(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let u = x.u
        let p = x.p
        let q = x.q
        let w = x.w
        let f = id * 64
        var pq = p * q.xyxy
        pq = pq + p
        fo[f + 52] = pq.x
        fo[f + 53] = pq.y
        fo[f + 54] = pq.z
        fo[f + 55] = pq.w
        let aq = abs(q - 1.0)
        fo[f + 56] = aq.x
        fo[f + 57] = aq.y
        let wf = w as simd<f32, 4>
        fo[f + 58] = wf.x
        fo[f + 59] = wf.y
        fo[f + 60] = wf.z
        fo[f + 61] = wf.w
        fo[f + 62] = cfg.m4[2].y
        let m = mat(q, q.yx)
        fo[f + 63] = (m * q).x + mix(q, q.yx, 0.5).y
    }
}

shader ints {
    uniform cfg: Cfg
    push pk: Push
    storage xs: &[In]
    storage io: [i32]

    compute run(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let j = x.j
        let u = x.u
        let p = x.p
        let w = x.w
        let g = id * 56
        io[g + 0] = i + j
        io[g + 1] = i - j
        io[g + 2] = i * j
        io[g + 3] = i / j
        io[g + 4] = i % j
        io[g + 5] = i << j
        io[g + 6] = i >> j
        io[g + 7] = i & j
        io[g + 8] = i | j
        io[g + 9] = i ^ j
        io[g + 10] = ~i
        io[g + 11] = -i
        io[g + 12] = abs(i)
        io[g + 13] = min(i, j)
        io[g + 14] = max(i, j)
        io[g + 15] = clamp(i, -100, 100)
    }

    compute run1(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let j = x.j
        let u = x.u
        let p = x.p
        let w = x.w
        let g = id * 56
        io[g + 16] = a as i32
        io[g + 17] = (a < b) as i32
        io[g + 18] = (a <= b) as i32
        io[g + 19] = (a == b) as i32
        io[g + 20] = (a != b) as i32
        io[g + 21] = (a > b) as i32
        io[g + 22] = (a >= b) as i32
        io[g + 23] = (i < j) as i32
        io[g + 24] = (i < j && a < b) as i32
        io[g + 25] = (i < j || a < b) as i32
        io[g + 26] = (!(i < j)) as i32
        io[g + 27] = u as i32
    }

    compute run2(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let j = x.j
        let u = x.u
        let p = x.p
        let w = x.w
        let g = id * 56
        let ws = w + w.yzwx
        io[g + 28] = ws.x
        io[g + 29] = ws.y
        io[g + 30] = ws.z
        io[g + 31] = ws.w
        let wm = w * w.wzyx
        io[g + 32] = wm.x
        io[g + 33] = wm.y
        io[g + 34] = wm.z
        io[g + 35] = wm.w
        let wd = w / w.yxwz
        io[g + 36] = wd.x
        io[g + 37] = wd.y
        io[g + 38] = wd.z
        io[g + 39] = wd.w
        let wr = w % w.zwxy
        io[g + 40] = wr.x
        io[g + 41] = wr.y
        io[g + 42] = wr.z
        io[g + 43] = wr.w
    }

    compute run3(id: u32) workgroup 16 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let b = x.b
        let i = x.i
        let j = x.j
        let u = x.u
        let p = x.p
        let w = x.w
        let g = id * 56
        let wl = w << pk.k
        io[g + 44] = wl.x
        io[g + 45] = wl.y
        io[g + 46] = wl.z
        io[g + 47] = wl.w
        let wh = w >> w.yzwx
        io[g + 48] = wh.x
        io[g + 49] = wh.y
        io[g + 50] = wh.z
        io[g + 51] = wh.w
        let pi = p as simd<i32, 4>
        io[g + 52] = pi.x
        io[g + 53] = pi.y
        io[g + 54] = pi.z
        io[g + 55] = pi.w
    }
}

shader uints {
    uniform cfg: Cfg
    storage xs: &[In]
    storage uo: [u32]

    compute run(id: u32) workgroup 32 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let i = x.i
        let u = x.u
        let v = x.v
        let q = x.q
        let z = x.z
        let h = id * 32
        uo[h + 0] = u + v
        uo[h + 1] = u - v
        uo[h + 2] = u * v
        uo[h + 3] = u / v
        uo[h + 4] = u % v
        uo[h + 5] = u << v
        uo[h + 6] = u >> v
        uo[h + 7] = u & v
        uo[h + 8] = u | v
        uo[h + 9] = u ^ v
        uo[h + 10] = ~u
        uo[h + 11] = min(u, v)
        uo[h + 12] = max(u, v)
        uo[h + 13] = clamp(u, 3, 1000)
        uo[h + 14] = a as u32
        uo[h + 15] = i as u32
    }

    compute run1(id: u32) workgroup 32 {
        if id >= cfg.n {
            return
        }
        let x = xs[id]
        let a = x.a
        let i = x.i
        let u = x.u
        let v = x.v
        let q = x.q
        let z = x.z
        let h = id * 32
        let zs = z + z.yx
        uo[h + 16] = zs.x
        uo[h + 17] = zs.y
        let zm = z * z
        uo[h + 18] = zm.x
        uo[h + 19] = zm.y
        let zd = z / z.yx
        uo[h + 20] = zd.x
        uo[h + 21] = zd.y
        let zh = z >> z.yx
        uo[h + 22] = zh.x
        uo[h + 23] = zh.y
        uo[h + 24] = xs.len()
        uo[h + 25] = (u > v) as u32
        uo[h + 26] = (u >= v) as u32
        uo[h + 27] = (u == v) as u32
        let zn = min(z, z.yx)
        uo[h + 28] = zn.x
        uo[h + 29] = zn.y
        let qu = q as simd<u32, 2>
        uo[h + 30] = qu.x
        uo[h + 31] = qu.y
    }
}

struct Out gpu { a: i32, b: u32, f: f32, v: simd<f32, 4> }

shader flow {
    uniform cfg: Cfg
    storage out: [Out]

    compute run(id: u32) workgroup 8 {
        if id >= cfg.n {
            return
        }
        let x = id as i32 - 9
        var r = 0
        if x % 3 == 0 {
            r = x * 7
        } else if x > 0 {
            r = 100 - x
        } else {
            r = 0 - x
        }
        var acc = 0
        for i in 0..10 {
            if i == x % 4 {
                continue
            }
            if i * i > id as i32 + 5 {
                break
            }
            acc += i * 3
        }
        var tri: u32 = 0
        for j in 0..id % 7 {
            tri += j
        }
        var m = 0
        match id % 5 {
            0 | 3 => m = 10,
            1 => {
                m = 20
            },
            _ => m = 30,
        }
        let arr = [x, x * 2, x * 3, x * 4]
        var buf = [0, 0, 0, 0]
        buf[id % 4] = r
        let pr = Out { a: acc, b: tri, f: 1.5, v: simd(0.0, 0.0, 0.0, 0.0) }
        var pc = pr
        pc.a += 1
        out[id].a = r + acc + m + arr[id % 4] + buf[id % 4] + pc.a - pr.a
        out[id].b = tri + (id << (id % 8)) >> 1
        out[id].f = (x as f32) * cfg.s + floor(0.5 * x as f32)
        let v = simd(x as f32, 1.0, 2.0, 3.0)
        out[id].v = cfg.m4 * v
        out[id].v.yw = simd(x as f32 * 0.5, min(x as f32, 2.5))
        if id % 3 == 1 {
            return
        }
        out[id].v.x = 0.0
    }
}

struct Cell gpu { count: u32, sum: i32 }

shader sync {
    storage cells: [Cell]
    storage scratch: [i32]
    storage sg: [u32]

    compute run(id: u32, local_id: u32, workgroup_id: u32) workgroup 64 {
        let c = id % 5
        let old = atomic_add(cells[c].count, 1)
        atomic_add(cells[c].sum, old as i32 * 2 + 1)
        scratch[id] = (id * 3) as i32
        barrier()
        let other = scratch[workgroup_id * 64 + (63 - local_id)]
        barrier()
        scratch[id] = other - local_id as i32 + workgroup_id as i32 * 1000
        let one: u32 = 1
        sg[2 * id] = subgroup_sum(one)
        sg[2 * id + 1] = subgroup_sum(local_id)
    }
}

shader vecs {
    uniform cfg: Cfg
    storage fs: [simd<f32, 4>]
    storage us: [simd<u32, 2>]

    compute run(id: u32) workgroup 4 {
        if id < fs.len() {
            fs[id] = fs[id] * cfg.s + simd(1.0, 2.0, 3.0, 4.0)
        }
        if id < us.len() {
            us[id] = us[id].yx * 3 + id
        }
    }
}

// Subnormals times 1 and 0.5, negated, and the least normal halved: the
// CPU keeps a subnormal, an Apple GPU flushes it to the zero of its sign
// (`ftz`, docs/gpu.md §10.9).
shader subn {
    storage sn: [f32]

    compute run(id: u32) workgroup 4 {
        let x = sn[id]
        sn[id + 4] = x * 1.0
        sn[id + 8] = x * 0.5
        sn[id + 12] = -x
    }
}

const N: u32 = 32

// The edge values the inputs are made of.
fn fval(k: u32) -> f32 {
    let z: f32 = 0.0
    let one: f32 = 1.0
    let e21: f32 = 0.000000000000000000001
    let e18: f32 = 0.000000000000000001
    let _ = e21 * e18
    let t: [f32; 16] = [
        0.0, z * -1.0, 1.0, -1.0, 0.1, -2.5, 3.0, 0.0001,
        1000000000000000000000000000000.0, one / z, z - one / z, z / z,
        16777217.0, 0.33333334, -0.0001, 2147483648.0,
    ]
    t[(k % 16) as usize]
}

fn ival(k: u32) -> i32 {
    let t: [i32; 12] = [0, 1, -1, 7, -7, 31, 32, -33, 2147483647, -2147483648, 123456789, 3]
    t[(k % 12) as usize]
}

fn input(k: u32) -> In {
    let small: [f32; 8] = [0.5, -1.25, 3.0, 9.5, -7.75, 0.0, 2.0, -0.1]
    In {
        a: fval(k),
        b: fval(k * 7 + 3),
        i: ival(k),
        j: ival(k * 5 + 2),
        u: ival(k * 3 + 1) as u32,
        v: ival(k + 4) as u32,
        p: simd<f32, 4>.from([small[(k % 8) as usize], fval(k + 2), small[((k + 3) % 8) as usize], 1.5]),
        q: simd<f32, 2>.from([small[((k + 1) % 8) as usize], small[((k + 5) % 8) as usize]]),
        w: simd<i32, 4>.from([ival(k), ival(k + 1), ival(k * 2 + 5), ival(k + 7)]),
        z: simd<u32, 2>.from([ival(k + 3) as u32, ival(k * 3) as u32]),
    }
}

fn cfg() -> Cfg {
    Cfg {
        n: N,
        s: 0.75,
        m4: [
            simd<f32, 4>.from([1.0, 2.0, 3.0, 4.0]),
            simd<f32, 4>.from([0.5, 0.25, 0.125, 1.0]),
            simd<f32, 4>.from([-1.0, 0.0, 1.0, 2.0]),
            simd<f32, 4>.from([3.0, -2.0, 0.5, 0.1]),
        ],
        m2: [simd<f32, 2>.from([2.0, -1.0]), simd<f32, 2>.from([0.5, 3.0])],
    }
}

// A line: KIND NAME, then each value.
fn head(o: &mut stdio.Stdout, kind: &[u8], name: &[u8], k: u32) {
    let _ = stdio.write(o, kind)
    let _ = stdio.write(o, " ")
    let _ = stdio.write(o, name)
    let _ = sink.print(o, ".{}", k)
}

fn fnum(o: &mut stdio.Stdout, v: f32) {
    if v != v {
        let _ = stdio.write(o, " nan")
    } else {
        let _ = sink.print(o, " {}", float.f32_bits(v))
    }
}

// sin and cos: the value, for an absolute tolerance.
fn fdec(o: &mut stdio.Stdout, v: f32) {
    let m = (v * 1000000000.0) as i64
    let _ = sink.print(o, " {}", m)
}

// What each f32 slot of arith is held to: 0 exactly, 1 within 2 ulps, 2
// within 2^-21 (its value printed times 10^9).
fn fkind(k: u32) -> u8 {
    if k == 15 || (k >= 19 && k <= 23) { 1 } else if k == 16 || k == 17 { 2 } else { 0 }
}

async fn main() -> u8 {
    var o = stdio.stdout()
    var e = stdio.stderr()
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => {
            let _ = sink.print(&mut e, "lanes: no device\n")
            host.end(2)
        }
    }
    let c = cfg()
    let pk = Push { k: 5, t: -0.375 }
    var xs: Buffer<In> = gpu.buffer<In>(&dev, N as usize, Usage.Storage).unwrap()
    for k in 0..N {
        xs.set(k as usize, &input(k))
    }
    var fo: Buffer<f32> = gpu.buffer<f32>(&dev, (N * 64) as usize, Usage.Storage).unwrap()
    var io: Buffer<i32> = gpu.buffer<i32>(&dev, (N * 56) as usize, Usage.Storage).unwrap()
    var uo: Buffer<u32> = gpu.buffer<u32>(&dev, (N * 32) as usize, Usage.Storage).unwrap()
    var out: Buffer<Out> = gpu.buffer<Out>(&dev, N as usize, Usage.Storage).unwrap()
    var cells: Buffer<Cell> = gpu.buffer<Cell>(&dev, 5, Usage.Storage).unwrap()
    var scratch: Buffer<i32> = gpu.buffer<i32>(&dev, 128, Usage.Storage).unwrap()
    var sg: Buffer<u32> = gpu.buffer<u32>(&dev, 256, Usage.Storage).unwrap()
    var fs: Buffer<simd<f32, 4>> = gpu.buffer<simd<f32, 4>>(&dev, 6, Usage.Storage).unwrap()
    var us: Buffer<simd<u32, 2>> = gpu.buffer<simd<u32, 2>>(&dev, 6, Usage.Storage).unwrap()
    for k in 0..6 {
        let kf = k as f32
        fs.set(k as usize, &simd<f32, 4>.from([kf, kf * 0.5, -kf, 100.0]))
        us.set(k as usize, &simd<u32, 2>.from([k * 7 + 1, 4000000000 + k]))
    }
    var sa = floats.load(&mut dev)
    var si = ints.load(&mut dev)
    var su = uints.load(&mut dev)
    var sf = flow.load(&mut dev)
    var ss = sync.load(&mut dev)
    var sv = vecs.load(&mut dev)
    sa.bind(cfg = &c, pk = &pk, xs = &xs, fo = &mut fo)
    sa.dispatch(run, groups = N / 16)
    si.bind(cfg = &c, pk = &pk, xs = &xs, io = &mut io)
    si.dispatch(run, groups = N / 16)
    su.bind(cfg = &c, xs = &xs, uo = &mut uo)
    su.dispatch(run, groups = N / 32)
    sf.bind(cfg = &c, out = &mut out)
    sf.dispatch(run, groups = (N + 7) / 8)
    ss.bind(cells = &mut cells, scratch = &mut scratch, sg = &mut sg)
    ss.dispatch(run, groups = 2)
    sv.bind(cfg = &c, fs = &mut fs, us = &mut us)
    sv.dispatch(run, groups = 2)
    await sa.readback(&fo)
    // arith
    let fv = fo.values()
    for k in 0..64 {
        let kd = fkind(k)
        if kd == 0 {
            head(&mut o, "exact", "arith.f", k)
        } else if kd == 1 {
            head(&mut o, "ulp 2", "arith.f", k)
        } else {
            head(&mut o, "abs 500", "arith.f", k)
        }
        for id in 0..N {
            let x = fv[(id * 64 + k) as usize]
            if kd == 2 {
                fdec(&mut o, x)
            } else {
                fnum(&mut o, x)
            }
        }
        let _ = stdio.write(&mut o, "\n")
    }
    let iv = io.values()
    for k in 0..56 {
        head(&mut o, "exact", "arith.i", k)
        for id in 0..N {
            let _ = sink.print(&mut o, " {}", iv[(id * 56 + k) as usize])
        }
        let _ = stdio.write(&mut o, "\n")
    }
    let uv = uo.values()
    for k in 0..32 {
        head(&mut o, "exact", "arith.u", k)
        for id in 0..N {
            let _ = sink.print(&mut o, " {}", uv[(id * 32 + k) as usize])
        }
        let _ = stdio.write(&mut o, "\n")
    }
    // flow
    let ov = out.values()
    let _ = stdio.write(&mut o, "exact flow.a")
    for id in 0..N {
        let _ = sink.print(&mut o, " {}", ov[id as usize].a)
    }
    let _ = stdio.write(&mut o, "\nexact flow.b")
    for id in 0..N {
        let _ = sink.print(&mut o, " {}", ov[id as usize].b)
    }
    let _ = stdio.write(&mut o, "\nexact flow.f")
    for id in 0..N {
        fnum(&mut o, ov[id as usize].f)
    }
    for l in 0..4 {
        let _ = sink.print(&mut o, "\nexact flow.v.{}", l as u32)
        for id in 0..N {
            fnum(&mut o, ov[id as usize].v.to_array()[l as usize])
        }
    }
    // sync
    let cv = cells.values()
    let _ = stdio.write(&mut o, "\nexact sync.cells")
    for k in 0..5 {
        let _ = sink.print(&mut o, " {}:{}", cv[k].count, cv[k].sum)
    }
    let sv2 = scratch.values()
    let _ = stdio.write(&mut o, "\nexact sync.mirror")
    for id in 0..128 {
        let _ = sink.print(&mut o, " {}", sv2[id])
    }
    // subgroup_sum(1) is the subgroup's size S; subgroup_sum(local_id) the
    // sum of its S consecutive local ids, from a multiple of S
    let gv = sg.values()
    let size = gv[0]
    var good = size > 0 && size <= 64
    for id in 0..128 {
        let s = gv[2 * id]
        let lid = (id % 64) as u32
        let first = lid / size * size
        if s != size || gv[2 * id + 1] != size * first + size * (size - 1) / 2 {
            good = false
        }
    }
    let _ = sink.print(&mut o, "\ndevice sync.subgroup size {}\nexact sync.subgroup.consistent {}", size, if good { 1 as u32 } else { 0 })
    // vecs
    let fsv = fs.values()
    let usv = us.values()
    let _ = stdio.write(&mut o, "\nexact vecs.f")
    for k in 0..6 {
        for l in 0..4 {
            fnum(&mut o, fsv[k].to_array()[l as usize])
        }
    }
    let _ = stdio.write(&mut o, "\nexact vecs.u")
    for k in 0..6 {
        let _ = sink.print(&mut o, " {} {}", usv[k].lane(0), usv[k].lane(1))
    }
    // subnormals: the CPU keeps them, an Apple GPU flushes them to zero
    var sn: Buffer<f32> = gpu.buffer<f32>(&dev, 16, Usage.Storage).unwrap()
    let e21: f32 = 0.000000000000000000001
    let e18: f32 = 0.000000000000000001
    let tiny: f32 = 0.000000000000000000000000000000000000011754944   // the least normal
    sn.set(0, &(e21 * e18 * 0.1))
    sn.set(1, &(e21 * e18 * -1.5))
    sn.set(2, &tiny)
    sn.set(3, &(tiny * -1.0))
    var ssn = subn.load(&mut dev)
    ssn.bind(sn = &mut sn)
    ssn.dispatch(run, groups = 1)
    await ssn.readback(&sn)
    let snv = sn.values()
    let _ = stdio.write(&mut o, "\nftz subn")
    for k in 0..16 {
        fnum(&mut o, snv[k])
    }
    let _ = stdio.write(&mut o, "\n")
    sn.release()
    xs.release()
    fo.release()
    io.release()
    uo.release()
    out.release()
    cells.release()
    scratch.release()
    sg.release()
    fs.release()
    us.release()
    dev.close()
    0
}
