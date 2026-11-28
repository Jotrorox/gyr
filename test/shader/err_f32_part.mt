// mote: check --target attiny85
// On a part without f32 (CAPS.fpu32) a lane computes in q<I,F>: the
// CPU-lanes engine refuses an f32 value of a compute stage at it
// (docs/shader.md §12.5).

struct C gpu { n: u32, k: f32 }

shader s {
    storage cs: [C]

    compute run(id: u32) workgroup 4 {
        cs[id].n = cs[id].n + 1 // error@+0: engine 'cpu_lanes' on a part without f32 (CAPS.fpu32): this value holds f32; a lane computes in q<I,F> there (docs/shader.md §12.5)
        cs[id].k = 0.5
    }
}

fn main() -> never {
    var cs: [C; 4] = undefined
    var sh = s.load()
    sh.bind(cs = &mut cs)
    sh.dispatch(run, groups = 1)
    loop {}
}
