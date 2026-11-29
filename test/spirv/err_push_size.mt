// mote: check --shaders --host macos-aarch64 --shader-engine spirv
// A push block larger than every Vulkan device takes (maxPushConstantsSize
// is 128 bytes or more; the engine lowers before the device is known) is
// the Vulkan engine's compile-time error at the binding, naming the engine
// (docs/gpu.md §4.1); a larger struct is a uniform's.

use gpu

struct Mid gpu { rows: [simd<f32, 4>; 9] }

shader mid {
    push k: Mid // error@+0: engine 'spirv' takes a push block of at most 128 bytes (Vulkan's maxPushConstantsSize on every device); bind a larger struct as a uniform
    storage out: [f32]

    compute run(id: u32) workgroup 64 {
        out[id] = k.rows[id % 9].x
    }
}

fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var sh = mid.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
