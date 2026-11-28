// mote: check --shaders --host macos-aarch64
// The Metal Shading Language the Metal engine writes of this shader
// (docs/gpu.md §10.2), macOS's default engine; test/msl/fixtures.txt
// records the OS's compiler accepting it (test/msl/fixture.sh).
// From test/shader/handle.mt: the handle on every engine (docs/shader.md §4): load, bind by name with
// the bindings' types, dispatch a compute stage, readback, submit; a
// handle kept in a struct, written as Shader<S, Loaded>; bound on every
// path, in a loop too.

use gpu

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }

shader s {
    uniform frame: Frame
    storage items: [Item]
    storage seen: &[u32]

    compute run(id: u32) workgroup 64 {
        if id < items.len() {
            items[id].v = frame.k * items[id].v + seen[id] as f32
        }
    }
}

// The handle on the Metal engine: load with the device, bind std.gpu
// buffers by name, dispatch, readback (docs/gpu.md §4.4).
async fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    let f = Frame { k: 0.5, count: 128 }
    var items = gpu.buffer<Item>(&dev, 128, gpu.Usage.Storage).unwrap()
    var seen = gpu.buffer<u32>(&dev, 128, gpu.Usage.Storage).unwrap()
    var sh = s.load(&mut dev)
    sh.bind(frame = &f, seen = &seen, items = &mut items)
    sh.dispatch(run, groups = 2)
    await sh.readback(&items)
    items.release()
    seen.release()
    dev.close()
    0
}
