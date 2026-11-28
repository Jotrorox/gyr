// mote: check --host macos-aarch64 --shader-engine spirv
// On the Vulkan engine, as on every engine, a binding of the wrong struct
// type is a compile error, not a validation-layer message at run time
// (doc.pdf; docs/gpu.md §4.4): a uniform takes &T of its struct, a storage
// binding a std.gpu Buffer of its element type.

use gpu

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }

shader s {
    uniform frame: Frame
    storage items: [Item]

    compute run(id: u32) workgroup 64 {
        items[id].v = frame.k
    }
}

async fn main() -> u8 {
    var dev = gpu.open_compute().unwrap()
    var items = gpu.buffer<Item>(&dev, 4, gpu.Usage.Storage).unwrap()
    var frames = gpu.buffer<Frame>(&dev, 4, gpu.Usage.Storage).unwrap()
    let one = Item { v: 0.0, n: 0 }
    var sh = s.load(&mut dev)
    sh.bind(frame = &one, items = &mut items) // error@+0: binding 'frame' of shader 's' takes &Frame, not &ram Item
    var host_items: [Item; 4] = [one; 4]
    sh.bind(items = &mut host_items) // error@+0: binding 'items' of shader 's' takes &mut gpu.Buffer<Item> on engine 'spirv', whose storage is GPU memory, not &mut ram [Item; 4]
    sh.bind(items = &mut frames) // error@+0: binding 'items' of shader 's' takes &mut gpu.Buffer<Item> on engine 'spirv', whose storage is GPU memory, not &mut ram Buffer<Frame>
    sh.dispatch(run, groups = 1)
    items.release()
    frames.release()
    dev.close()
    0
}
