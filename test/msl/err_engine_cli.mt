// mote: check --host linux-aarch64 --shader-engine msl
// A host offers the engines its manifest's GPU lists, and every host the
// CPU-lanes engine (docs/shader.md §11.1): Metal is macOS's.

use gpu

struct Item gpu { v: f32, n: u32 }

shader s {
    storage items: [Item]

    compute run(id: u32) workgroup 64 {
        items[id].v = 1.0
    }
}

fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var items = gpu.buffer<Item>(&dev, 4, gpu.Usage.Storage).unwrap()
    var sh = s.load(&mut dev)
    sh.bind(items = &mut items)
    sh.dispatch(run, groups = 1)
    gpu.finish(&mut dev)
    items.release()
    dev.close()
    0
}
