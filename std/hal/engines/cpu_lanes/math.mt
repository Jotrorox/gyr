// hal.engines.cpu_lanes: the f32 of the generated kernels (docs/shader.md
// §12.2): the mask an f32 vector selects with, and the intrinsics std.simd
// has no operation for, a lane at a time. A part without f32 loads
// math.avr.mt instead, which has none of it.
//
// sqrt is within an ulp (Newton's iteration on the argument scaled into
// [0.25, 1) by powers of 4, which are exact); sin and cos are Cephes'
// sinf and cosf (the argument reduced by pi/4 in three parts, a minimax
// polynomial on the octant), within 2^-22 of the value for |x| below
// 8192, the precision a GPU's sin gives; floor is exact.

// m's bits as the mask a simd<f32, 4> selects with.
pub fn mask_f(m: simd<u32, 4>) -> mask<f32, 4> {
    let v = simd<f32, 4>.from([
        if m.lane(0) != 0 { 1.0 } else { 0.0 },
        if m.lane(1) != 0 { 1.0 } else { 0.0 },
        if m.lane(2) != 0 { 1.0 } else { 0.0 },
        if m.lane(3) != 0 { 1.0 } else { 0.0 },
    ])
    v != simd<f32, 4>.splat(0.0)
}

pub fn sqrt1(x: f32) -> f32 {
    if x == 0.0 {
        return x
    }
    if !(x > 0.0) {
        let zero: f32 = 0.0
        return zero / zero   // a negative number or NaN: NaN
    }
    if x > 340282346638528859811704183484516925440.0 {
        return x   // infinity
    }
    var m = x
    var s: f32 = 1.0
    var k: u32 = 0
    while m >= 1.0 && k < 80 {
        m = m * 0.25
        s = s * 2.0
        k += 1
    }
    while m < 0.25 && k < 160 {
        m = m * 4.0
        s = s * 0.5
        k += 1
    }
    var y = m * 0.5 + 0.5
    for _ in 0..5 {
        y = (y + m / y) * 0.5
    }
    y * s
}

pub fn floor1(x: f32) -> f32 {
    if !(x < 8388608.0 && x > -8388608.0) {
        return x   // integral already, infinite or NaN
    }
    let t = (x as i32) as f32
    if t > x { t - 1.0 } else { t }
}

// Cephes' sinf and cosf: octant j of x (x × 4/pi), the remainder z.
fn octant(x: f32, cos: bool) -> f32 {
    var neg = false
    var a = x
    if a < 0.0 {
        a = -a
        neg = !cos
    }
    if !(a < 8192.0) {
        if a > 8192.0 || a < 8192.0 {
            return 0.0
        }
        let zero: f32 = 0.0
        return zero / zero
    }
    var j = (a * 1.27323954473516) as i32
    var y = j as f32
    if j & 1 == 1 {
        j += 1
        y += 1.0
    }
    if cos {
        j = j + 2
    }
    j = j & 7
    if j > 3 {
        neg = !neg
        j -= 4
    }
    let z = ((a - y * 0.78515625) - y * 0.00024187564849853515625) - y * 0.0000000377489497744594108
    let zz = z * z
    var r: f32 = 0.0
    if j == 1 || j == 2 {
        r = ((zz * 0.00002443315711809948 - 0.001388731625493765) * zz + 0.04166664568298827) * zz * zz - zz * 0.5 + 1.0
    } else {
        let p1 = zz * 0.00019515295891
        r = ((-p1 + 0.0083321608736) * zz - 0.16666654611) * zz * z + z
    }
    if neg { -r } else { r }
}

pub fn sin1(x: f32) -> f32 {
    octant(x, false)
}

pub fn cos1(x: f32) -> f32 {
    octant(x, true)
}

pub fn sqrt4(v: simd<f32, 4>) -> simd<f32, 4> {
    simd<f32, 4>.from([sqrt1(v.lane(0)), sqrt1(v.lane(1)), sqrt1(v.lane(2)), sqrt1(v.lane(3))])
}

pub fn floor4(v: simd<f32, 4>) -> simd<f32, 4> {
    simd<f32, 4>.from([floor1(v.lane(0)), floor1(v.lane(1)), floor1(v.lane(2)), floor1(v.lane(3))])
}

pub fn sin4(v: simd<f32, 4>) -> simd<f32, 4> {
    simd<f32, 4>.from([sin1(v.lane(0)), sin1(v.lane(1)), sin1(v.lane(2)), sin1(v.lane(3))])
}

pub fn cos4(v: simd<f32, 4>) -> simd<f32, 4> {
    simd<f32, 4>.from([cos1(v.lane(0)), cos1(v.lane(1)), cos1(v.lane(2)), cos1(v.lane(3))])
}
