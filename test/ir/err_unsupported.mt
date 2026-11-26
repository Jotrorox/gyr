// mote: ir --after lower
// What the front end accepts but the Phase 1 IR has no code for is
// reported at the construct (docs/ir.md §8), once per function.
fn grow() -> usize {
    // error@+1: a growing array in a function no entry point reaches (docs/stacks.md §1) is not supported by the Phase 1 IR
    var g: [u8; >..] = []
    g.len
}

fn untyped() -> u8 {
    // error@+1: an integer without a width (give the binding a type) is not supported by the Phase 1 IR
    let a = [1, 2, 3]
    0
}

fn one() -> u8 { 1 }

// error@+1: a function value outside a call is not supported by the Phase 1 IR
fn handler() -> fn() -> u8 { one }

fn local_fn() -> u8 {
    let g = one
    g()
}

// A function with a fn parameter is expanded where it is called, so one
// that calls itself is expanded until the limit.
// error@+1: expanding 'loop_fn' here nests more than IR_MAX_INLINE (8) calls of functions with fn parameters
fn loop_fn(f: fn() -> u8, n: u8) -> u8 { if n == 0 { 0 } else { loop_fn(f, n - f()) } }

fn deep() -> u8 { loop_fn(one, 3) }

// A float in the body is the error; a function whose signature names one
// is left to a call that reaches it (the eager lowering, docs/ir.md §8).
fn float(x: f32) -> u8 { 0 }

fn float_local() -> u8 {
    // error@+1: f32 on a part without a single-precision FPU (CAPS.fpu32) is not supported by the Phase 1 IR
    let x: f32 = 1.5
    0
}
