// std.gpu: the device a shader runs on, its buffers, and the frame
// (docs/gpu.md §5). doc.pdf's particle loop:
//
//     var dev = await gpu.open(&win)                     // device + queue
//     var buf = dev.buffer<Particle>(10_000, Usage.Storage).unwrap()
//     var sh  = particles.load(&mut dev)                 // Shader<particles, Loaded>
//     while !win.close_requested() {
//         sh.bind(frame = &frame, ps = &buf)
//         sh.dispatch(step, groups = 10_000 / 64 + 1)
//         sh.draw(corner, shade, instances = 10_000, vertices = 4, topology = TriangleStrip)
//         await dev.present()                            // the frame fence is a future
//     }
//     buf.release()
//
// A window comes from outside std (SDL3 through bindgen, the OS): anything
// that implements Surface. The backend is `gpu.backend`, the module the
// host manifest's GPU gives the program's shader engine (docs/gpu.md
// §10.1): gpu.metal for msl (macOS's default), gpu.vulkan for spirv
// (Linux's, and macOS's through MoltenVK with [shader] engine = "spirv");
// every call into it goes through the functions of the one interface both
// give (docs/gpu.md §5.1). The device and the buffers are affine: a buffer never released
// is a compile error. A frame's fence is a future: on macOS a wait thread
// (wait.macos.mt) waits on it and wakes the executor through a pipe, so a
// task that waits on the GPU costs nothing while it waits.

use hal.host
use fmt.sink
use os.clock
use os.stdio
use gpu.backend
use gpu.backend.{Wsi, Buf, Tex}

pub use gpu.backend.Error

// The backend's engine (backend.ENGINE): what a window draws through.
pub const ENGINE_SPIRV: u8 = 1   // gpu.vulkan: a VkSurfaceKHR
pub const ENGINE_MSL: u8 = 2     // gpu.metal: a CAMetalLayer
pub const ENGINE_CPU: u8 = 3     // gpu.cpu: the CPU-lanes engine's, no device (docs/gpu.md §11)

// What a window gives the device: for Vulkan the instance extensions its
// surface needs and the surface it makes for an instance (0 when it
// cannot), for Metal its CAMetalLayer (0 when it has none), and its size
// in pixels. A window answers the engine's and may give 0 for the other's.
pub trait Surface {
    fn vk_extensions(&self) -> Names
    fn vk_surface(&self, instance: u64) -> u64
    fn metal_layer(&self) -> usize
    fn pixels(&self) -> Size
}

// The program's GPU engine, as its backend says: ENGINE_SPIRV or
// ENGINE_MSL. A window made for one (SDL's SDL_WINDOW_VULKAN or
// SDL_WINDOW_METAL) asks it.
pub fn engine() -> u8 { backend.ENGINE }

// An array of C strings (the window system's own) and its length.
pub struct Names {
    pub addr: usize,
    pub count: u32,
}

pub struct Size {
    pub width: u32,
    pub height: u32,
}

pub affine struct Gpu {
    d: backend.Device,
    w: Waiter,
}

pub enum Usage {
    Storage,    // a shader's storage binding
    Uniform,    // a shader's uniform binding
}

pub enum Topology { PointList, LineList, LineStrip, TriangleList, TriangleStrip }

pub enum Blend { Opaque, Alpha, Additive }

// n values of T in memory the CPU and the GPU both see: what a storage
// binding is given (docs/gpu.md §5.3).
pub affine struct Buffer<T> {
    b: Buf,
    n: usize,
    device: u64,
}

// The device with a swapchain on the window's surface.
pub async fn open<S: Surface>(win: &S) -> Result<Gpu, Error> {
    let metal = backend.ENGINE == ENGINE_MSL
    let cpu = backend.ENGINE == ENGINE_CPU
    var wsi = Wsi { ext_addr: 0, ext_count: 0 }
    if !metal && !cpu {
        let names = win.vk_extensions()
        wsi = Wsi { ext_addr: names.addr, ext_count: names.count }
    }
    let inst = backend.create_instance(&wsi)?
    // the CPU-lanes engine draws nothing: it asks the window for no surface
    let surface = if cpu { 0 } else if metal { win.metal_layer() as u64 } else { win.vk_surface(inst) }
    if surface == 0 && !cpu {
        return Err(Error.Surface)
    }
    var d = backend.open(inst, surface, profiling())?
    let px = win.pixels()
    if let Err(e) = backend.swapchain(&mut d, px.width, px.height) {
        backend.close(d)
        return Err(e)
    }
    Ok(Gpu { d: d, w: waiter() })
}

// A device with no window: compute stages and readback only.
pub fn open_compute() -> Result<Gpu, Error> {
    let wsi = Wsi { ext_addr: 0, ext_count: 0 }
    let inst = backend.create_instance(&wsi)?
    let d = backend.open(inst, 0, profiling())?
    Ok(Gpu { d: d, w: waiter() })
}

pub fn close(g: Gpu) {
    let Gpu { d, w } = g
    stop(w)
    backend.close(d)
}

// The swapchain's size in pixels (it follows the window: a present that
// finds the surface resized makes it again).
pub fn size(g: &Gpu) -> Size {
    let (w, h) = backend.size(&g.d)
    Size { width: w, height: h }
}

// The backend's device, for the shader engine's runtime (docs/gpu.md §4.4).
pub fn device(g: &mut Gpu) -> &mut backend.Device { &mut g.d }

// The next presented frame is copied out as it is presented (docs/gpu.md
// §5.7): false when the swapchain's images cannot be copied from.
pub fn capture(g: &mut Gpu) -> bool { backend.capture(&mut g.d) }

// The captured frame once the GPU has finished it (the second present
// after `capture`): width x height pixels of 4 bytes, rows from the top,
// in the swapchain's format (`format`: B, G, R, A for VK_FORMAT_B8G8R8A8_*).
pub fn captured(g: &Gpu) -> Option<&mapped [u8]> {
    let a = backend.captured(&g.d)
    if a == 0 {
        return None
    }
    let (w, h) = backend.size(&g.d)
    Some(host.view(g, a, 4 * w as usize * h as usize))
}

// The swapchain's pixel format (a VkFormat on the Vulkan backend).
pub fn format(g: &Gpu) -> u32 { backend.format(&g.d) }

// ---- buffers ---------------------------------------------------------------------

pub fn buffer<T>(g: &Gpu, n: usize, usage: Usage) -> Result<Buffer<T>, Error> {
    let bits: u32 = match usage {
        Usage.Storage => 0x20,
        Usage.Uniform => 0x10,
    }
    let bytes = (n * host.size_of<T>()) as u64
    let b = backend.buffer(&g.d, if bytes == 0 { 16 } else { bytes }, bits)?
    Ok(Buffer { b: b, n: n, device: backend.device_handle(&g.d) })
}

pub fn len<T>(b: &Buffer<T>) -> usize { b.n }

// Value i of the buffer, written / read through the mapping. The GPU sees a
// write from the next frame on; a read sees what the last finished frame
// wrote (after a present or a submit).
pub fn set<T>(b: &mut Buffer<T>, i: usize, v: &T) {
    let n = host.size_of<T>()
    if i >= b.n {
        let e: Option<u8> = None
        let _ = e.unwrap()
    }
    backend.write(&b.b, (i * n) as u64, host.addr_of(v), n as u64)
}

pub fn get<T>(b: &Buffer<T>, i: usize, out: &mut T) {
    let n = host.size_of<T>()
    if i >= b.n {
        let e: Option<u8> = None
        let _ = e.unwrap()
    }
    backend.read(&b.b, (i * n) as u64, host.addr_of(out), n as u64)
}

// The buffer's values as a slice of the mapping (docs/gpu.md §5.3): what
// set and get copy one at a time, all at once. The same rule holds: the
// GPU sees a write from the next frame on, a read sees what the last
// finished frame wrote. The CPU-lanes engine's kernels work on these
// slices (docs/gpu.md §11).
pub fn values<T>(b: &Buffer<T>) -> &mapped [T] { host.view_as<T, Buffer<T>>(b, b.b.addr, b.n) }

pub fn values_mut<T>(b: &mut Buffer<T>) -> &mut mapped [T] {
    let a = b.b.addr
    let n = b.n
    host.view_mut_as<T, Buffer<T>>(b, a, n)
}

// The buffer's backend handle, for the engine's bind (docs/gpu.md §4.4).
pub fn raw<T>(b: &Buffer<T>) -> &Buf { &b.b }

pub fn release<T>(b: Buffer<T>) {
    let Buffer { b, n, device } = b
    let _ = n
    backend.buffer_free_on(device, b)
}

// ---- textures and samplers ----------------------------------------------------------

// A texture's texels (docs/shader.md §7.1's formats): four f32, four bytes
// read as f32 in 0..1, one f32, one u32.
pub enum Format { F32x4, U8x4, F32, U32 }

// width x height texels in GPU memory, sampled or written by a shader
// (docs/gpu.md §5.3). Affine: release it.
pub affine struct Texture {
    t: Tex,
    device: u64,
}

pub fn texture(g: &Gpu, width: u32, height: u32, format: Format) -> Result<Texture, Error> {
    let (vf, texel): (u32, u32) = match format {
        Format.F32x4 => (109, 16),     // VK_FORMAT_R32G32B32A32_SFLOAT
        Format.U8x4 => (37, 4),        // VK_FORMAT_R8G8B8A8_UNORM
        Format.F32 => (100, 4),        // VK_FORMAT_R32_SFLOAT
        Format.U32 => (98, 4),         // VK_FORMAT_R32_UINT
    }
    let t = backend.texture(&g.d, width, height, vf, texel)?
    Ok(Texture { t: t, device: backend.device_handle(&g.d) })
}

// The texels, width x height of them, rows from the top, copied in on the
// spot.
pub fn fill(t: &Texture, g: &mut Gpu, bytes: &[u8]) {
    let want = t.t.width as usize * t.t.height as usize * t.t.texel as usize
    if bytes.len() != want {
        let e: Option<u8> = None
        let _ = e.unwrap()
    }
    backend.texture_write(&mut g.d, &t.t, host.addr(bytes), want as u64)
}

// The texels as the GPU left them, width x height of them, rows from the
// top, into out (exactly the texture's bytes), on the spot: what a submit
// or a present finished wrote (a storage texture a stage wrote, a render
// target drawn into; docs/gpu.md §10.8).
pub fn read_texture(t: &Texture, g: &mut Gpu, out: &mut [u8]) {
    let want = t.t.width as usize * t.t.height as usize * t.t.texel as usize
    if out.len() != want {
        let e: Option<u8> = None
        let _ = e.unwrap()
    }
    backend.texture_read(&mut g.d, &t.t, host.addr(out), want as u64)
}

// Draws render into t from here on, not the window (docs/gpu.md §10.8):
// t is cleared to black (and its depth, for a draw with depth, to 1) by
// the frame's first draw into it, which a later draw adds to; the window
// needs none, so a program with no window (open_compute) draws off the
// screen. t's format is a colour a fragment stage's simd<f32, 4> writes
// (f32x4, u8x4, f32): false for a u32 texture, and nothing changes. A
// target stays the device's until target_window or another target; release
// a texture after that.
pub fn target(g: &mut Gpu, t: &Texture) -> bool { backend.target(&mut g.d, &t.t) }

// Draws render into the window's next image again.
pub fn target_window(g: &mut Gpu) { backend.target_window(&mut g.d) }

// The commands recorded so far start on the GPU now, without waiting for
// them (the handle's submit(), docs/shader.md §4): a later present, submit
// or readback still waits for everything before it.
pub fn flush(g: &mut Gpu) { backend.flush(&mut g.d) }

pub fn raw_texture(t: &Texture) -> &Tex { &t.t }

pub fn release_texture(t: Texture) {
    let Texture { t, device } = t
    backend.texture_free_on(device, t)
}

// How a shader's sample reads a texture: linear or nearest filtering,
// clamped to the edge.
pub affine struct Sampler {
    s: u64,
    device: u64,
}

pub fn sampler(g: &Gpu, linear: bool) -> Result<Sampler, Error> {
    let s = backend.sampler(&g.d, linear)?
    Ok(Sampler { s: s, device: backend.device_handle(&g.d) })
}

pub fn raw_sampler(s: &Sampler) -> u64 { s.s }

pub fn release_sampler(s: Sampler) {
    let Sampler { s, device } = s
    backend.sampler_free_on(device, s)
}

// ---- the frame ---------------------------------------------------------------------

// Ends the frame: submits what the shaders recorded, presents the image,
// and waits (as a future: the executor runs other tasks, or sleeps) until
// the frame before it has finished on the GPU, so the next frame may be
// recorded into its resources.
pub async fn present(g: &mut Gpu) {
    backend.present_begin(&mut g.d)
    await settle(g)
}

// Submits what is recorded without presenting (compute), and waits until
// the GPU has finished it: a buffer's get then reads what it wrote.
pub async fn submit(g: &mut Gpu) {
    if backend.submit_begin(&mut g.d) {
        await settle(g)
    }
}

// The same, waiting on the spot: for a program with no executor.
pub fn finish(g: &mut Gpu) {
    if backend.submit_begin(&mut g.d) {
        let f = backend.frame_fence(&g.d)
        wait_here(&mut g.w, backend.device_handle(&g.d), f)
        backend.frame_done(&mut g.d)
        report(&g.d)
    }
}

async fn settle(g: &mut Gpu) {
    let f = backend.frame_fence(&g.d)
    if f != 0 {
        await wait(&mut g.w, backend.device_handle(&g.d), f)
    }
    backend.frame_done(&mut g.d)
    report(&g.d)
}

// ---- mote prof --gpu (docs/gpu.md §7) ------------------------------------------------

fn profiling() -> bool { host.prof_gpu() }

// A stage's name for the frame lines: `mote-gpu: stage MARK NAME`, written
// once, when the shader is loaded.
pub fn name_stage(mark: u8, name: &[u8]) {
    if host.prof_gpu() {
        var e = stdio.stderr()
        let _ = sink.print(&mut e, "mote: prof gpu stage {} ", mark as u32)
        let _ = stdio.write(&mut e, name)
        let _ = stdio.write(&mut e, "\n")
    }
}

// The finished frame's line: its number, the CPU's clock at its end (ns),
// and each timestamp as MARK:NS from the frame's start.
fn report(d: &backend.Device) {
    if host.prof_gpu() {
        var ns: [u64; 64] = [0; 64]
        var marks: [u8; 64] = [0; 64]
        let n = backend.last_profile(d, &mut ns, &mut marks)
        var e = stdio.stderr()
        let _ = sink.print(&mut e, "mote: prof gpu frame {} cpu {} gpu {}", backend.frame_number(d), clock.monotonic_ns(), n)
        for i in 1..n {
            let _ = sink.print(&mut e, " {}:{}", marks[i as usize] as u32, ns[i as usize])
        }
        let _ = stdio.write(&mut e, "\n")
    }
}
