// mote: check --host linux-aarch64 --shader-engine cpu_lanes
// Textures are a GPU's (docs/shader.md §12.6): a compute stage that reads
// one is refused on the CPU-lanes engine at the read.

struct Texture { id: u32 }   // what a GPU engine's std.gpu would give

shader s {
    texture img: texture<f32>
    storage out: [f32]

    compute run(id: u32) workgroup 4 {
        out[id] = img.read(simd(id, 0)) // error@+0: engine 'cpu_lanes' has no textures: sample, read and write need a GPU engine (a host whose CAPS.gpu is true, docs/shader.md §12.6)
    }
}

fn main() {
    var out: [f32; 4] = [0.0; 4]
    var sh = s.load()
    let t = Texture { id: 1 }
    sh.bind(out = &mut out, img = &t)
    sh.dispatch(run, groups = 1)
}
