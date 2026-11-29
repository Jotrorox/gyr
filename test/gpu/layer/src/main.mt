// mote: check --host macos-aarch64
// The window path of std.gpu over Metal with no window on the desktop
// (docs/gpu.md §10.5, §10.9): the surface is a CAMetalLayer this program
// makes and puts in no window, which vends drawables as a window's layer
// does. A frame drawn into it (a quad over the left half), captured and
// presented: the captured pixels; then the layer resized (setDrawableSize,
// what SDL does to a window's layer when the window is), and the next
// frames: gpu.size follows the layer, and the capture is the new size.
// Prints a line per check for test/gpu/run.sh.
use gpu
use gpu.objc
use gpu.objc.{CGSize, msg, msg1, sel, class}
use gpu.{Buffer, Usage}
use hal.host
use fmt.sink
use os.stdio

struct V gpu { pos: simd<f32, 4>, col: simd<f32, 4> }

shader quad {
    storage vs: &[V]

    vertex put(id: u32, v: u32) -> Position {
        let x = vs[v]
        Position { clip: x.pos, @col: x.col }
    }

    fragment shade(col: simd<f32, 4>) -> simd<f32, 4> { col }
}

// A layer of our own: the surface on Metal; on Vulkan (MoltenVK) a
// headless surface (VK_EXT_headless_surface), whose swapchain is the size
// asked for.
struct Layer {
    layer: usize,
    w: u32,
    h: u32,
    names: [usize; 2],
}

static SURFACE_EXT: [u8; 15] = "VK_KHR_surface\0"
static HEADLESS_EXT: [u8; 24] = "VK_EXT_headless_surface\0"

struct HeadlessInfo c {
    sType: u32,
    pNext: usize,
    flags: u32,
}

extern "C" {
    fn vkCreateHeadlessSurfaceEXT(instance: u64, info: &HeadlessInfo, allocator: usize, surface: &mut u64) -> i32
}

// a gpu.Surface
fn vk_extensions(s: &Layer) -> gpu.Names { gpu.Names { addr: host.addr_of(&s.names), count: 2 } }

fn vk_surface(s: &Layer, instance: u64) -> u64 {
    let _ = s
    let info = HeadlessInfo { sType: 1000256000, pNext: 0, flags: 0 }   // VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT
    var surf: u64 = 0
    if vkCreateHeadlessSurfaceEXT(instance, &info, 0, &mut surf) != 0 {
        return 0
    }
    surf
}

fn metal_layer(s: &Layer) -> usize { s.layer }

fn pixels(s: &Layer) -> gpu.Size { gpu.Size { width: s.w, height: s.h } }

fn v(x: f32, y: f32) -> V { V { pos: simd<f32, 4>.from([x, y, 0.0, 1.0]), col: simd<f32, 4>.from([0.0, 1.0, 0.0, 1.0]) } }

// Green pixels (B, G, R, A bytes) of a capture, and its size.
fn count(o: &mut stdio.Stdout, name: &[u8], dev: &gpu.Gpu) {
    let s = dev.size()
    var green: u32 = 0
    var left: u32 = 0
    match dev.captured() {
        Some(px) => {
            for y in 0..s.height {
                for x in 0..s.width {
                    let k = (4 * (y * s.width + x)) as usize
                    if px[k + 1] == 255 && px[k] == 0 && px[k + 2] == 0 {
                        green += 1
                        if x < s.width / 2 {
                            left += 1
                        }
                    }
                }
            }
        }
        None => {}
    }
    let _ = sink.print(o, "exact layer.{} {}x{} green {} left {}\n", name, s.width, s.height, green, left)
}

async fn main() -> u8 {
    var o = stdio.stdout()
    let l = objc.retain(msg(class("CAMetalLayer\0"), sel("layer\0")))
    if l == 0 {
        let _ = sink.print(&mut o, "layer: no CAMetalLayer\n")
        host.end(2)
    }
    var surf = Layer { layer: l, w: 64, h: 48, names: [0, 0] }
    surf.names = [host.addr(&SURFACE_EXT), host.addr(&HEADLESS_EXT)]
    var dev = match await gpu.open(&surf) {
        Ok(d) => d,
        Err(_) => {
            let _ = sink.print(&mut o, "layer: no device\n")
            host.end(2)
        }
    }
    var vb: Buffer<V> = gpu.buffer<V>(&dev, 4, Usage.Storage).unwrap()
    let left: [V; 4] = [v(-1.0, -1.0), v(0.0, -1.0), v(-1.0, 1.0), v(0.0, 1.0)]
    for i in 0..4 {
        vb.set(i, &left[i])
    }
    var sh = quad.load(&mut dev)
    sh.bind(vs = &vb)
    // a frame captured as it is presented, read after the next present
    let _ = dev.capture()
    sh.draw(put, shade, vertices = 4, topology = TriangleStrip)
    await dev.present()
    sh.draw(put, shade, vertices = 4, topology = TriangleStrip)
    await dev.present()
    count(&mut o, "first", &dev)
    // the layer resized, as a window's is (Metal: a headless surface has no
    // size of its own to change)
    let metal = gpu.engine() == gpu.ENGINE_MSL
    if metal {
        let _ = objc.msg_set_size(l, sel("setDrawableSize:\0"), CGSize { width: 100.0, height: 30.0 })
        let _ = dev.capture()
        sh.draw(put, shade, vertices = 4, topology = TriangleStrip)
        await dev.present()
        sh.draw(put, shade, vertices = 4, topology = TriangleStrip)
        await dev.present()
        count(&mut o, "resized", &dev)
    }
    // a frame that draws nothing still presents a cleared drawable
    let _ = dev.capture()
    await dev.present()
    await dev.present()
    count(&mut o, "empty", &dev)
    vb.release()
    dev.close()
    objc.release(l)
    0
}
