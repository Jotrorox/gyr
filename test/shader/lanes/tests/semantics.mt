// mote: check
// The CPU-lanes engine's lowering of each part of Lane Mote (docs/shader.md
// §12.2, §12.3), every invocation's result against the same computation
// written in scalar Mote: an if whose condition differs between lanes,
// with an else, a var assigned in both; a for with a uniform bound whose
// body breaks and continues in some lanes; a for with a varying bound; a
// match; integer division by zero and of the least i32 by -1; shifts by a
// varying count; conversions; a lane-local array indexed by a varying
// index and written there; a matrix times a vector; swizzles written;
// atomic_add's sequential meaning; barrier's phases; subgroup_sum; the
// math intrinsics.

struct Out gpu { a: i32, b: u32, f: f32, v: simd<f32, 4> }
struct Cfg gpu { n: u32, k: i32, scale: f32, m: [simd<f32, 4>; 4] }
struct Cell gpu { count: u32, sum: i32 }

shader sem {
    uniform cfg: Cfg
    storage out: [Out]
    storage cells: [Cell]
    storage scratch: [i32]

    compute flow(id: u32) workgroup 8 {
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
        let d = x / (x % 4)
        let q = (0 - 2147483647 - 1) / (x / x - 2)
        let s = (id << (id % 8)) >> 1
        let arr = [x, x * 2, x * 3, x * 4]
        var buf = [0, 0, 0, 0]
        buf[id % 4] = r
        out[id].a = r + acc + m + d + arr[id % 4] + buf[id % 4] + (q / 2147483647)
        out[id].b = tri + s
        out[id].f = (x as f32) * cfg.scale + floor(0.5 * x as f32)
        let v = simd(x as f32, 1.0, 2.0, 3.0)
        out[id].v = cfg.m * v
        out[id].v.yw = simd(sqrt(abs(x as f32)), min(x as f32, 2.5))
    }

    compute count(id: u32, local_id: u32, workgroup_id: u32) workgroup 16 {
        let c = id % 5
        let old = atomic_add(cells[c].count, 1)
        atomic_add(cells[c].sum, old as i32 * 2 + 1)
        scratch[id] = (id * 3) as i32
        barrier()
        let mine = local_id
        let other = scratch[workgroup_id * 16 + (15 - local_id)]
        barrier()
        scratch[id] = other - mine as i32 + subgroup_sum(1)
    }
}

// flow, in scalar Mote
fn flow_ref(id: u32, cfg: &Cfg) -> Out {
    let x = id as i32 - 9
    var r: i32 = 0
    if x % 3 == 0 {
        r = x * 7
    } else if x > 0 {
        r = 100 - x
    } else {
        r = 0 - x
    }
    var acc: i32 = 0
    var i: i32 = 0
    while i < 10 {
        if i == x % 4 {
            i += 1
            continue
        }
        if i * i > id as i32 + 5 {
            break
        }
        acc += i * 3
        i += 1
    }
    var tri: u32 = 0
    for j in 0..id % 7 {
        tri += j
    }
    let mm = id % 5
    let m: i32 = if mm == 0 || mm == 3 { 10 } else if mm == 1 { 20 } else { 30 }
    let dv = x % 4
    let d = if dv == 0 { 0 } else { x / dv }
    let qd = (if x == 0 { 0 } else { x / x }) - 2   // a lane divides by zero to 0
    let mn: i32 = 0 - 2147483647 - 1
    let q = if qd == -1 { mn } else { mn / qd }   // -MIN wraps to MIN on a lane
    let s = (id << (id % 8)) >> 1
    let arr = [x, x * 2, x * 3, x * 4]
    let a = r + acc + m + d + arr[(id % 4) as usize] + r + (q / 2147483647)
    let xf = x as f32
    let half: f32 = 0.5
    let fl = half * xf
    let ffl = (fl as i32) as f32
    let floor_ = if ffl > fl { ffl - 1.0 } else { ffl }
    let v = simd<f32, 4>.from([xf, 1.0, 2.0, 3.0])
    let mv = cfg.m[0] * v.lane(0) + cfg.m[1] * v.lane(1) + cfg.m[2] * v.lane(2) + cfg.m[3] * v.lane(3)
    Out { a: a, b: tri + s, f: xf * cfg.scale + floor_, v: mv }
}

fn cfg() -> Cfg {
    Cfg {
        n: 21,
        k: 3,
        scale: 0.75,
        m: [
            simd<f32, 4>.from([1.0, 2.0, 3.0, 4.0]),
            simd<f32, 4>.from([0.5, 0.25, 0.125, 1.0]),
            simd<f32, 4>.from([-1.0, 0.0, 1.0, 2.0]),
            simd<f32, 4>.from([3.0, -2.0, 0.5, 0.0]),
        ],
    }
}

#[test]
fn flow_matches() {
    let c = cfg()
    var out: [Out; 24] = [Out { a: 0, b: 0, f: 0.0, v: simd<f32, 4>.splat(0.0) }; 24]
    var cells: [Cell; 5] = [Cell { count: 0, sum: 0 }; 5]
    var scratch: [i32; 32] = [0; 32]
    var sh = sem.load()
    sh.bind(cfg = &c, out = &mut out, cells = &mut cells, scratch = &mut scratch)
    sh.dispatch(flow, groups = 3)
    for id in 0..21 {
        let e = flow_ref(id as u32, &c)
        let o = out[id]
        assert(o.a == e.a)
        assert(o.b == e.b)
        assert(o.f == e.f)
        assert(o.v.lane(0) == e.v.lane(0) && o.v.lane(2) == e.v.lane(2))
        let x = (id as i32 - 9) as f32
        let ax = if x < 0.0 { -x } else { x }
        // sqrt within an ulp: its square back within two ulps of |x|
        let sq = o.v.lane(1)
        assert(sq * sq <= ax * 1.0000003 && sq * sq >= ax * 0.9999997)
        let small: f32 = 2.5
        assert(o.v.lane(3) == (if x < small { x } else { small }))
    }
    for id in 21..24 {
        assert(out[id].a == 0 && out[id].b == 0)   // past n: returned at once
    }
}

#[test]
fn atomics_barrier_subgroup() {
    let c = cfg()
    var out: [Out; 1] = [Out { a: 0, b: 0, f: 0.0, v: simd<f32, 4>.splat(0.0) }; 1]
    var cells: [Cell; 5] = [Cell { count: 0, sum: 0 }; 5]
    var scratch: [i32; 32] = [0; 32]
    var sh = sem.load()
    sh.bind(cfg = &c, out = &mut out, cells = &mut cells, scratch = &mut scratch)
    sh.dispatch(count, groups = 2)
    // 32 invocations, id % 5: cells 0 and 1 get 7, the others 6; the old
    // values 0..n-1 in lane order, so sum = n * n
    for k in 0..5 {
        let n: u32 = if k < 2 { 7 } else { 6 }
        assert(cells[k].count == n)
        assert(cells[k].sum == (n * n) as i32)
    }
    // after the first barrier every invocation reads its mirror's write;
    // subgroup_sum(1) counts the 4 lanes of a pass
    for id in 0..32 {
        let wg = id / 16
        let l = id % 16
        let other = (wg * 16 + (15 - l)) * 3
        assert(scratch[id] == (other as i32) - (l as i32) + 4)
    }
}

// sin and cos within 2^-20 of the value, against a few known ones.
shader trig {
    storage xs: [f32]

    compute run(id: u32) workgroup 4 {
        let x = xs[id]
        xs[id] = sin(x) * 10.0 + cos(x)
    }
}

#[test]
fn sin_cos() {
    var xs: [f32; 4] = [0.0, 1.5707963, 3.1415927, -0.5]
    var sh = trig.load()
    sh.bind(xs = &mut xs)
    sh.dispatch(run, groups = 1)
    let want: [f32; 4] = [1.0, 10.0, -1.0, -3.9166865]   // sin x × 10 + cos x
    for i in 0..4 {
        let d = xs[i] - want[i]
        let tol: f32 = 0.00002
        assert(d < tol && d > -tol)
    }
}
