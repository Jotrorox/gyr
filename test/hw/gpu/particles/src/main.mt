// mote: check --host macos-aarch64
// The particle gate (Phase 4 tasks 91 and 93, docs/gpu.md §9, §10.6):
// doc.pdf's particle demo, 10 000 particles stepped by a compute stage and
// drawn as instanced quads, on the Mac's GPU through Metal (the default
// engine: SDL_WINDOW_METAL and the view's CAMetalLayer), or through
// MoltenVK with --shader-engine spirv (SDL_WINDOW_VULKAN and its surface).
// The window is SDL3's, bound through bindgen (src/c/sdl/sdl.mt, as `mote
// bindgen` wrote it), SDL_vulkan.h's three functions and SDL_metal.h's two
// declared here. `mote prof --gpu` measures it (test/hw/gpu/run.sh).
//
// The shader is doc.pdf's with one addition, so that the particles stay in
// view for the run's length (doc.pdf's fall out of it in under a second):
// a particle bounces off the edges of clip space, and its life wraps.
//
//     test/hw/gpu/particles [FRAMES [CAPTURE.ppm]]
//
// runs FRAMES frames (0: until the window closes) and with CAPTURE writes
// frame 120 as a binary PPM.
use c.sdl
use gpu
use gpu.{Buffer, Usage, Names, Size}
use hal.host
use os.env
use os.file

struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

type V2 = simd<f32, 2>

shader particles {
    uniform frame: Frame
    storage ps:    [Particle]                 // read-write buffer, length from the binding

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]                        // lane-local copy
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        if p.pos.y < -1.0 {
            p.pos.y = -1.0
            p.vel.y = -p.vel.y
        }
        if p.pos.x < -1.0 || p.pos.x > 1.0 {
            p.vel.x = -p.vel.x
        }
        if p.life < 0.0 {
            p.life += 1.0
        }
        ps[id] = p
    }

    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        let offset = [simd(-1.0, -1.0), simd(1.0, -1.0), simd(-1.0, 1.0), simd(1.0, 1.0)][v]
        Position { clip: simd(p.pos + offset * 0.01, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }
}

// SDL_vulkan.h and SDL_metal.h by hand: their handles are raw pointers,
// which Mote makes from no integer, and std.gpu's handles are numbers
// (docs/gpu.md §6).
extern "C" {
    fn SDL_Vulkan_GetInstanceExtensions(count: &mut u32) -> usize
    fn SDL_Vulkan_CreateSurface(window: *mut sdl.SDL_Window, instance: u64, allocator: usize, surface: &mut u64) -> bool
    fn SDL_Vulkan_LoadLibrary(path: usize) -> bool
    fn SDL_Metal_CreateView(window: *mut sdl.SDL_Window) -> usize
    fn SDL_Metal_GetLayer(view: usize) -> usize
    fn SDL_Metal_DestroyView(view: usize)
}

// The window, a gpu.Surface: on Metal its view's CAMetalLayer.
struct Window c {
    w: *mut sdl.SDL_Window,
    view: usize,
}

fn vk_extensions(w: &Window) -> Names {
    var n: u32 = 0
    let a = SDL_Vulkan_GetInstanceExtensions(&mut n)
    Names { addr: a, count: n }
}

fn vk_surface(w: &Window, instance: u64) -> u64 {
    var s: u64 = 0
    if SDL_Vulkan_CreateSurface(w.w, instance, 0, &mut s) { s } else { 0 }
}

fn metal_layer(w: &Window) -> usize {
    if w.view == 0 { 0 } else { SDL_Metal_GetLayer(w.view) }
}

fn pixels(w: &Window) -> Size {
    var x: i32 = 0
    var y: i32 = 0
    let _ = sdl.SDL_GetWindowSizeInPixels(w.w, &mut x, &mut y)
    Size { width: x as u32, height: y as u32 }
}

// Whether the window was asked to close or Escape pressed: every pending
// event read, none waited for (a poll, not a wait).
fn close_requested(w: &Window) -> bool {
    let _ = w
    var ev = sdl.SDL_Event { bytes: [0; 16] }
    var quit = false
    while sdl.SDL_PollEvent(&mut ev) {
        let t = (ev.bytes[0] & 0xFFFF_FFFF) as u32
        if t == sdl.SDL_EVENT_QUIT || t == sdl.SDL_EVENT_WINDOW_CLOSE_REQUESTED {
            quit = true
        }
        if t == sdl.SDL_EVENT_KEY_DOWN && (ev.bytes[3] & 0xFFFF_FFFF) == 41 {
            quit = true
        }
    }
    quit
}

static TITLE: [u8; 10] = "particles\0"
// SDL's own search finds no loader outside its default paths on macOS
static LOADER: [u8; 36] = "/opt/homebrew/lib/libvulkan.1.dylib\0"

const N: u32 = 10000

// Argument k as a number (0 when there is none).
fn arg_num(k: usize) -> u32 {
    var b: [u8; 16] = [0; 16]
    let n = env.arg(k, &mut b).unwrap_or(0)
    var v: u32 = 0
    for i in 0..n {
        if b[i] >= b'0' && b[i] <= b'9' {
            v = v * 10 + (b[i] - b'0') as u32
        }
    }
    v
}

async fn main() -> u8 {
    if !sdl.SDL_Init(sdl.SDL_INIT_VIDEO) {
        host.end(2)   // async main's result is not the status (docs/exec.md §16)
    }
    // the window the engine draws through (std.gpu's backend says which)
    let metal = gpu.engine() == gpu.ENGINE_MSL
    if !metal && !SDL_Vulkan_LoadLibrary(0) && !SDL_Vulkan_LoadLibrary(host.addr(&LOADER)) {
        host.end(3)   // async main's result is not the status (docs/exec.md §16)
    }
    let kind = if metal { sdl.SDL_WINDOW_METAL } else { sdl.SDL_WINDOW_VULKAN }
    let w = sdl.SDL_CreateWindow(&TITLE[0], 1280, 720, kind | sdl.SDL_WINDOW_RESIZABLE)
    if w.is_null() {
        host.end(4)   // async main's result is not the status (docs/exec.md §16)
    }
    let win = Window { w: w, view: if metal { SDL_Metal_CreateView(w) } else { 0 } }
    var dev = match await gpu.open(&win) {
        Ok(d) => d,
        Err(_) => host.end(5),
    }
    var buf: Buffer<Particle> = gpu.buffer<Particle>(&dev, N as usize, Usage.Storage).unwrap()
    // a fountain: from the bottom centre, upward, spread in x and speed
    var seed: u32 = 12345
    let half: f32 = 0.5
    for i in 0..N {
        seed = seed *% 1664525 +% 1013904223
        let a = (seed >> 8) as f32 / 16777216.0
        seed = seed *% 1664525 +% 1013904223
        let b = (seed >> 8) as f32 / 16777216.0
        let p = Particle { pos: V2.from([0.0, -0.95]), vel: V2.from([(a - half) * 1.2, b * 3.0 + 1.5]), life: b }
        buf.set(i as usize, &p)
    }
    var sh = particles.load(&mut dev)
    let frame = Frame { dt: 0.016, gravity: V2.from([0.0, -9.8]), count: N }
    let frames = arg_num(1)
    var n: u32 = 0
    while !close_requested(&win) {
        sh.bind(frame = &frame, ps = &mut buf)
        sh.dispatch(step, groups = N / 64 + 1)
        sh.draw(corner, shade, instances = N, vertices = 4, topology = TriangleStrip)
        if n == 120 {
            let _ = gpu.capture(&mut dev)
        }
        await dev.present()                   // the frame fence is a future
        n += 1
        if n == 122 {
            save(&dev)
        }
        if n == frames {
            break
        }
    }
    buf.release()
    dev.close()
    if win.view != 0 {
        SDL_Metal_DestroyView(win.view)
    }
    sdl.SDL_DestroyWindow(w)
    sdl.SDL_Quit()
    0
}

// The captured frame as a binary PPM at argument 2's path.
fn save(dev: &gpu.Gpu) {
    var path: [u8; 256] = [0; 256]
    let n = match env.arg(2, &mut path) {
        Some(n) => n,
        None => return,
    }
    let px = match gpu.captured(dev) {
        Some(p) => p,
        None => return,
    }
    let sz = gpu.size(dev)
    var f = match file.create(&path[0..n]) {
        Ok(f) => f,
        Err(_) => return,
    }
    var head: [u8; 32] = [0; 32]
    var h: usize = 0
    head[0] = b'P'
    head[1] = b'6'
    h = 2
    let parts: [u32; 3] = [sz.width, sz.height, 255]
    for v in parts {
        head[h] = b'\n'
        h += 1
        var d: [u8; 10] = [0; 10]
        var k: usize = 0
        var x = v
        loop {
            d[k] = b'0' + (x % 10) as u8
            k += 1
            x = x / 10
            if x == 0 {
                break
            }
        }
        while k > 0 {
            k -= 1
            head[h] = d[k]
            h += 1
        }
    }
    head[h] = b'\n'
    h += 1
    let _ = file.write(&mut f, &head[0..h])
    var row: [u8; 16384] = [0; 16384]
    let wd = sz.width as usize
    for y in 0..sz.height as usize {
        for x in 0..wd {
            let i = 4 * (y * wd + x)
            row[3 * x] = px[i + 2]
            row[3 * x + 1] = px[i + 1]
            row[3 * x + 2] = px[i]
        }
        let _ = file.write(&mut f, &row[0..3 * wd])
    }
    let _ = file.close(f)
}
