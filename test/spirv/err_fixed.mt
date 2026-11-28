// mote: check --host macos-aarch64 --shader-engine spirv
// A lane type the Vulkan engine cannot lower is its compile-time error at
// the user's line, naming the engine (doc.pdf: "a body that uses one an
// engine lacks is a compile error naming the engine and the line, as with
// program"; docs/gpu.md §4.1): q<I,F> lanes are the CPU-lanes engine's.

use gpu

struct Cell gpu { v: q<8, 8>, w: q<8, 8> }

shader fixed {
    storage cells: [Cell] // error@+0: q<I,F> lanes are the CPU-lanes engine's: engine 'spirv' has no fixed point

    compute halve(id: u32) workgroup 64 {
        var c = cells[id]
        c.v = c.v * 0.5
        cells[id] = c
    }
}

fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var sh = fixed.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
