// mote: ir --verify --after simd --target rp2350
// A vector or a mask returned from a function the RP2350 holds in no
// register (docs/simd.md §4.3): the stage simd passes it through an sret
// slot, and the verifier takes the call's result as written in place (it
// took it for a register's, an internal error after the stage).

#[noinline]
fn twice(m: simd<i32, 4>) -> simd<i32, 4> {
    m +% m
}

#[noinline]
fn odd(m: simd<i32, 4>) -> mask<i32, 4> {
    (m & simd<i32, 4>.splat(1)) != simd<i32, 4>.splat(0)
}

static var OUT: [i32; 4] = [0; 4]

fn main() -> never {
    let v = simd<i32, 4>.from([1, 2, 3, 4])
    let r = odd(v).select(twice(v), v)
    OUT[0] = r.lane(0)
    OUT[1] = r.lane(1)
    loop {}
}
