// mote: check --host macos-aarch64
// A push block larger than Metal's setBytes takes (4096 bytes) is the
// Metal engine's compile-time error at the binding, naming the engine
// (docs/gpu.md §10.2); a larger struct is a uniform's.

use gpu

struct Big gpu { rows: [simd<f32, 4>; 257] }

shader big {
    push k: Big // error@+0: engine 'msl' takes a push block of at most 4096 bytes (Metal's setBytes); bind a larger struct as a uniform
    storage out: [f32]

    compute run(id: u32) workgroup 64 {
        out[id] = k.rows[id % 257].x
    }
}

fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var sh = big.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
