// mote: check --host macos-aarch64 --shader-engine cpu_lanes
// A program that uses std.gpu binds std.gpu's buffers on every engine, the
// CPU-lanes engine's too, so that it runs unchanged on each (docs/shader.md
// §13, docs/gpu.md §11): a host array bound there is an error at it.

use gpu

struct Item gpu { v: f32, n: u32 }

shader s {
    storage items: [Item]

    compute run(id: u32) workgroup 4 {
        items[id].v = 1.5
    }
}

fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var arr: [Item; 4] = [Item { v: 0.0, n: 0 }; 4]
    var sh = s.load(&mut dev)
    sh.bind(items = &mut arr) // error@+0: binding 'items' of shader 's' takes &mut gpu.Buffer<Item>: a program that uses std.gpu binds its buffers on every engine, 'cpu_lanes' too, not &mut ram [Item; 4]
    sh.dispatch(run, groups = 1)
    dev.close()
    0
}
