// gpu.metal: std.gpu's Metal backend (docs/gpu.md §10). It gives the
// functions and types of gpu.vulkan's interface (docs/gpu.md §5.1) over
// Metal, reached through the Objective-C runtime (gpu.objc): std.gpu calls
// it as `gpu.backend` when the program's shader engine is msl, the default
// on macOS (docs/shader.md §11.1), and the msl engine's generated source
// calls prog_load, the binds, dispatch and draw.
//
// The model, as gpu.vulkan's: the system's default device (Apple silicon's
// GPU), one command queue, FRAMES = 2 frames in flight. A frame is a
// command buffer (retained until its completion has been waited for),
// made by the first command after the last present or submit, with a
// 64 KB uniform ring of shared memory (each bind of a uniform appends to
// it) and, under mote prof --gpu, a counter sample buffer of the GPU's
// timestamps at the encoders' boundaries. A dispatch is a compute encoder
// of its own (Metal orders encoders of one command buffer and tracks the
// buffers' hazards, which is gpu.vulkan's barrier); the draws of a frame
// share a render encoder into the layer's next drawable, cleared black by
// the frame's first; present ends the frame, presents the drawable,
// commits and moves on to the other frame, whose command buffer the
// caller awaits (frame_fence, wait_fence: waitUntilCompleted on the wait
// thread). Every buffer is shared memory, the CPU's and the GPU's on
// Apple silicon: `write` and `read` are copies through its contents.
//
// Clip space has +y up, Metal's own (no viewport flip). Objects made by
// alloc, new or copy are released here; an autoreleased one (a command
// buffer, an encoder, a drawable, a descriptor) by the frame's pool,
// drained when the frame is committed.

use hal.host
use os.stdio
use fmt.sink
use gpu.objc
use gpu.objc.{CGSize, MTLClearColor, MTLOrigin, MTLRegion, MTLSize, NSRange, msg, msg1, msg2, msg3, msg4, sel, class}

pub const FRAMES: usize = 2
pub const RING: u64 = 65536          // a frame's uniform ring, bytes
pub const SAMPLES: u32 = 64          // a frame's timestamps
pub const UBO_ALIGN: u64 = 256       // a uniform's offset in the ring (Metal's constant buffer alignment)
pub const ENGINE: u8 = 2             // gpu.ENGINE_MSL (docs/gpu.md §10.1)

// A binding's kind (the engine's table, as gpu.vulkan's).
pub const K_UNIFORM: u8 = 1
pub const K_STORAGE: u8 = 2
pub const K_TEXTURE: u8 = 3
pub const K_SAMPLER: u8 = 4

pub const S_COMPUTE: u8 = 1
pub const S_VERTEX: u8 = 2
pub const S_FRAGMENT: u8 = 3

// The buffer indices the msl engine gives the storage buffers' lengths and
// the push binding (hal.engines.msl's BUF_LEN, BUF_PUSH).
pub const BUF_LEN: usize = 29
pub const BUF_PUSH: usize = 30

// Metal's numbers (the SDK's headers).
const PIXEL_BGRA8: u32 = 80          // MTLPixelFormatBGRA8Unorm
const LOAD_LOAD: usize = 1           // MTLLoadActionLoad
const LOAD_CLEAR: usize = 2          // MTLLoadActionClear
const STORE_STORE: usize = 1         // MTLStoreActionStore
const DONT_SAMPLE: usize = 0xFFFF_FFFF_FFFF_FFFF   // MTLCounterDontSample
const STATUS_COMPLETED: usize = 4    // MTLCommandBufferStatusCompleted
const PIXEL_DEPTH32F: usize = 252    // MTLPixelFormatDepth32Float
const PIXEL_R32UINT: u32 = 53        // MTLPixelFormatR32Uint
const CMP_LESS: usize = 1            // MTLCompareFunctionLess
const CMP_ALWAYS: usize = 7          // MTLCompareFunctionAlways
const USAGE_RENDER_TARGET: usize = 4 // MTLTextureUsageRenderTarget
const STORAGE_PRIVATE: usize = 2     // MTLStorageModePrivate

pub enum Error {
    NoLoader,        // no Metal device (MTLCreateSystemDefaultDevice gave none)
    NoDevice,        // no command queue
    NoMemory,        // a buffer or texture refused
    Surface,         // the window gave no CAMetalLayer
    Swapchain,       // the layer could not be configured
    Pipeline,        // the OS's compiler refused the shader's source, or a pipeline
    Vulkan(i32),     // (gpu.vulkan's; never here)
}

// What a window gives a device: nothing on Metal (gpu.vulkan's instance
// extensions); the layer comes from Surface.metal_layer.
pub struct Wsi {
    pub ext_addr: usize,
    pub ext_count: u32,
}

pub struct Frame {
    cmd: usize,          // the command buffer, retained; 0 when none
    ring: usize,         // the uniform ring (an MTLBuffer)
    ring_addr: usize,
    uoff: u64,
    nq: u32,             // timestamps sampled
    marks: [u8; 64],     // what each follows (docs/gpu.md §7)
    sbuf: usize,         // the counter sample buffer, 0 without timestamps
    submitted: bool,
    early: [usize; 8],   // command buffers a flush committed before cmd (retained), checked at frame_done
    nearly: u32,
}

pub affine struct Device {
    dev: usize,
    queue: usize,
    layer: usize,        // the CAMetalLayer, 0 for a device with no window
    format: u32,
    width: u32,
    height: u32,
    frames: [Frame; 2],
    cur: usize,
    recording: bool,
    pool: usize,         // the frame's autorelease pool
    enc: usize,          // the render encoder open, 0 none
    drawable: usize,     // this frame's drawable, 0 before its first draw
    cleared: bool,       // this frame's drawable was cleared
    frame_no: u64,
    nprogs: u8,
    pass_mark: u8,
    prof: bool,
    ts_ok: bool,         // the GPU samples timestamps at stage boundaries
    last_ns: [u64; 64],
    last_marks: [u8; 64],
    last_n: u32,
    cap_want: bool,
    cap_done: bool,
    cap_frame: usize,
    cap_ready: bool,
    cap: Buf,
    tgt: usize,          // the render target (an MTLTexture, retained); 0: the window's drawable
    tgt_fmt: u32,
    tgt_frame: u64,      // the frame that cleared the target
    pass_tex: usize,     // the colour texture the open render encoder draws into
    depth: usize,        // the depth texture of the target drawn into (Depth32Float, private)
    depth_w: u32,
    depth_h: u32,
    depth_for: usize,    // the colour texture whose depth it holds
    ds_test: usize,      // depth-stencil states: less, written (a draw with depth)
    ds_none: usize,      // always, not written
}

// A buffer: shared memory, its contents mapped for its life.
pub struct Buf {
    pub buffer: u64,
    pub memory: u64,
    pub addr: usize,
    pub bytes: u64,
}

pub struct Tex {
    pub image: u64,      // the MTLTexture
    pub format: u32,     // its MTLPixelFormat
    pub width: u32,
    pub height: u32,
    pub texel: u32,
}

// A stage as the msl engine's Image gives it: its kind, its entry's name
// (an offset into the names), a compute stage's threads a threadgroup.
pub struct Stage {
    pub kind: u8,
    pub name: u32,
    pub workgroup: u32,
}

pub struct Prog {
    lib: usize,
    fns: [usize; 8],
    kinds: [u8; 8],
    pipes: [usize; 8],        // a compute stage's pipeline state
    wg: [u32; 8],
    gkeys: [u32; 16],         // a render pipeline's key: vs | fs << 4 | topology << 8 | blend << 12 | format << 16
    gpipes: [usize; 16],
    ngpipes: u32,
    nstages: u32,
    bkinds: [u8; 16],
    nbind: u32,
    push: u32,
    bufs: [usize; 16],        // what each slot has bound: a buffer, a texture, a sampler
    offs: [u64; 16],          // a uniform's offset in the ring
    lens: [u32; 16],          // a storage buffer's bytes (the shader's mote_len)
    push_data: [u8; 4096],    // the push block (hal.engines.msl MAX_PUSH: setBytes takes 4 KB)
    mark: u8,
}

extern "C" {
    fn MTLCreateSystemDefaultDevice() -> usize
    fn memcpy(dst: usize, src: usize, n: usize) -> usize
}

// Ends the program: a Metal error in a frame (docs/gpu.md §5.6).
fn fail(r: i32) {
    let e: Result<(), i32> = Err(r)
    e.unwrap()
}

// The NSString s's text on stderr (a compiler's message).
fn say(s: usize) {
    if s == 0 {
        return
    }
    let p = msg(s, sel("UTF8String\0"))
    var n: usize = 0
    while host.mem_u8(p + n) != 0 && n < 65536 {
        n += 1
    }
    var e = stdio.stderr()
    let _ = stdio.write(&mut e, "mote: gpu.metal: ")
    let _ = stdio.write(&mut e, host.view(&n, p, n))
    let _ = stdio.write(&mut e, "\n")
}

// ---- the device -------------------------------------------------------------------

// Metal needs no instance: the window's layer is the surface.
pub fn create_instance(wsi: &Wsi) -> Result<u64, Error> {
    let _ = wsi
    Ok(0)
}

fn new_frame() -> Frame {
    Frame { cmd: 0, ring: 0, ring_addr: 0, uoff: 0, nq: 0, marks: [0; 64], sbuf: 0, submitted: false, early: [0; 8], nearly: 0 }
}

// The system's default device and a command queue; surface is the
// window's CAMetalLayer (0: a device for compute alone).
pub fn open(instance: u64, surface: u64, prof: bool) -> Result<Device, Error> {
    let _ = instance
    let dev = MTLCreateSystemDefaultDevice()
    if dev == 0 {
        return Err(Error.NoLoader)
    }
    let queue = msg(dev, sel("newCommandQueue\0"))
    if queue == 0 {
        objc.release(dev)
        return Err(Error.NoDevice)
    }
    var d = Device {
        dev: dev,
        queue: queue,
        layer: surface as usize,
        format: PIXEL_BGRA8,
        width: 0,
        height: 0,
        frames: [new_frame(), new_frame()],
        cur: 0,
        recording: false,
        pool: 0,
        enc: 0,
        drawable: 0,
        cleared: false,
        frame_no: 0,
        nprogs: 0,
        pass_mark: 0xFF,
        prof: prof,
        ts_ok: false,
        last_ns: [0; 64],
        last_marks: [0; 64],
        last_n: 0,
        cap_want: false,
        cap_done: false,
        cap_frame: 0,
        cap_ready: false,
        cap: Buf { buffer: 0, memory: 0, addr: 0, bytes: 0 },
        tgt: 0,
        tgt_fmt: 0,
        tgt_frame: 0,
        pass_tex: 0,
        depth: 0,
        depth_w: 0,
        depth_h: 0,
        depth_for: 0,
        ds_test: depth_state(dev, CMP_LESS, true),
        ds_none: depth_state(dev, CMP_ALWAYS, false),
    }
    let set = if prof { timestamp_set(dev) } else { 0 }
    d.ts_ok = set != 0
    for k in 0..FRAMES {
        let ring = msg2(dev, sel("newBufferWithLength:options:\0"), RING as usize, 0)
        if ring == 0 {
            close(d)
            return Err(Error.NoMemory)
        }
        d.frames[k].ring = ring
        d.frames[k].ring_addr = msg(ring, sel("contents\0"))
        if set != 0 {
            let desc = objc.new("MTLCounterSampleBufferDescriptor\0")
            let _ = msg1(desc, sel("setCounterSet:\0"), set)
            let _ = msg1(desc, sel("setStorageMode:\0"), 0)
            let _ = msg1(desc, sel("setSampleCount:\0"), SAMPLES as usize)
            var err: usize = 0
            d.frames[k].sbuf = msg2(dev, sel("newCounterSampleBufferWithDescriptor:error:\0"), desc, host.addr_of(&err))
            objc.release(desc)
            if d.frames[k].sbuf == 0 {
                d.ts_ok = false
            }
        }
    }
    Ok(d)
}

// A depth-stencil state: the depth compared by cmp, written or not (no
// stencil). A draw with depth takes LESS and written; one without, ALWAYS
// and not written: every render pass has a depth attachment (§10.8).
fn depth_state(dev: usize, cmp: usize, write: bool) -> usize {
    let desc = objc.new("MTLDepthStencilDescriptor\0")
    let _ = msg1(desc, sel("setDepthCompareFunction:\0"), cmp)
    let _ = msg1(desc, sel("setDepthWriteEnabled:\0"), if write { 1 } else { 0 })
    let s = msg1(dev, sel("newDepthStencilStateWithDescriptor:\0"), desc)
    objc.release(desc)
    s
}

// The device's timestamp counter set ("timestamp", MTLCommonCounterSetTimestamp),
// when it samples at stage boundaries (Apple silicon does; at dispatch
// boundaries it does not): 0 otherwise.
fn timestamp_set(dev: usize) -> usize {
    if !objc.yes(objc.msg1_bool(dev, sel("supportsCounterSampling:\0"), 0)) {
        return 0
    }
    let sets = msg(dev, sel("counterSets\0"))
    if sets == 0 {
        return 0
    }
    let n = msg(sets, sel("count\0"))
    for i in 0..n {
        let s = msg1(sets, sel("objectAtIndex:\0"), i)
        let name = msg(msg(s, sel("name\0")), sel("UTF8String\0"))
        let want = "timestamp\0"
        var same = true
        for j in 0..want.len() {
            if host.mem_u8(name + j) != want[j] {
                same = false
                break
            }
        }
        if same {
            return s
        }
    }
    0
}

pub fn close(d: Device) {
    var d = d
    // the frames in flight first
    for k in 0..FRAMES {
        let f = &mut d.frames[k]
        for i in 0..f.nearly {
            let _ = msg(f.early[i as usize], sel("waitUntilCompleted\0"))
            objc.release(f.early[i as usize])
        }
        f.nearly = 0
        if f.cmd != 0 {
            let _ = msg(f.cmd, sel("waitUntilCompleted\0"))
            objc.release(f.cmd)
            f.cmd = 0
        }
        objc.release(f.ring)
        objc.release(f.sbuf)
    }
    if d.pool != 0 {
        objc.drain(d.pool)
    }
    objc.release(d.cap.buffer as usize)
    objc.release(d.tgt)
    objc.release(d.depth)
    objc.release(d.ds_test)
    objc.release(d.ds_none)
    objc.release(d.queue)
    objc.release(d.dev)
    d.leak()
}

// The layer's drawables: width x height pixels of BGRA8, the device's,
// copyable (framebufferOnly off, for capture), presented in step with the
// display.
pub fn swapchain(d: &mut Device, width: u32, height: u32) -> Result<(), Error> {
    if d.layer == 0 {
        return Err(Error.Surface)
    }
    let l = d.layer
    let _ = msg1(l, sel("setDevice:\0"), d.dev)
    let _ = msg1(l, sel("setPixelFormat:\0"), PIXEL_BGRA8 as usize)
    let _ = msg1(l, sel("setFramebufferOnly:\0"), 0)
    let _ = objc.msg_set_size(l, sel("setDrawableSize:\0"), CGSize { width: width as f64, height: height as f64 })
    // what the layer took
    let s = objc.msg_size(l, sel("drawableSize\0"))
    if s.width < 1.0 || s.height < 1.0 {
        return Err(Error.Swapchain)
    }
    d.width = s.width as u32
    d.height = s.height as u32
    Ok(())
}

pub fn size(d: &Device) -> (u32, u32) { (d.width, d.height) }

pub fn format(d: &Device) -> u32 { d.format }

pub fn device_handle(d: &Device) -> u64 { d.dev as u64 }

pub fn frame_number(d: &Device) -> u64 { d.frame_no }

// ---- buffers ------------------------------------------------------------------------

pub fn buffer(d: &Device, bytes: u64, usage: u32) -> Result<Buf, Error> {
    let _ = usage
    let b = msg2(d.dev, sel("newBufferWithLength:options:\0"), bytes as usize, 0)   // MTLResourceStorageModeShared
    if b == 0 {
        return Err(Error.NoMemory)
    }
    Ok(Buf { buffer: b as u64, memory: 0, addr: msg(b, sel("contents\0")), bytes: bytes })
}

// A command buffer retains what it uses: the buffer's memory outlives a
// frame in flight that still reads it.
pub fn buffer_free_on(device: u64, b: Buf) {
    let _ = device
    objc.release(b.buffer as usize)
}

pub fn write(b: &Buf, off: u64, src: usize, n: u64) {
    let _ = memcpy(b.addr + off as usize, src, n as usize)
}

pub fn read(b: &Buf, off: u64, dst: usize, n: u64) {
    let _ = memcpy(dst, b.addr + off as usize, n as usize)
}

// ---- textures and samplers -------------------------------------------------------------

// std.gpu names a texture's format by its VkFormat (gpu.vulkan's): the
// same texels as MTLPixelFormat.
fn pixel_format(vk: u32) -> u32 {
    match vk {
        109 => 125,     // R32G32B32A32_SFLOAT: RGBA32Float
        37 => 70,       // R8G8B8A8_UNORM: RGBA8Unorm
        100 => 55,      // R32_SFLOAT: R32Float
        98 => 53,       // R32_UINT: R32Uint
        _ => 125,
    }
}

pub fn texture(d: &Device, width: u32, height: u32, format: u32, texel: u32) -> Result<Tex, Error> {
    let pf = pixel_format(format)
    let desc = msg4(class("MTLTextureDescriptor\0"), sel("texture2DDescriptorWithPixelFormat:width:height:mipmapped:\0"), pf as usize, width as usize, height as usize, 0)
    let _ = msg1(desc, sel("setUsage:\0"), 3 | USAGE_RENDER_TARGET)   // ShaderRead | ShaderWrite | RenderTarget
    let _ = msg1(desc, sel("setStorageMode:\0"), 0)    // Shared
    let t = msg1(d.dev, sel("newTextureWithDescriptor:\0"), desc)
    if t == 0 {
        return Err(Error.NoMemory)
    }
    Ok(Tex { image: t as u64, format: pf, width: width, height: height, texel: texel })
}

pub fn texture_write(d: &mut Device, t: &Tex, src: usize, n: u64) {
    let _ = d
    let _ = n
    let r = MTLRegion { origin: MTLOrigin { x: 0, y: 0, z: 0 }, size: MTLSize { width: t.width as u64, height: t.height as u64, depth: 1 } }
    let _ = objc.msg_replace(t.image as usize, sel("replaceRegion:mipmapLevel:withBytes:bytesPerRow:\0"), r, 0, src, (t.width * t.texel) as usize)
}

// The texels into dst, rows from the top (a shared texture: what the
// command buffers that finished wrote).
pub fn texture_read(d: &mut Device, t: &Tex, dst: usize, n: u64) {
    let _ = d
    let _ = n
    let r = MTLRegion { origin: MTLOrigin { x: 0, y: 0, z: 0 }, size: MTLSize { width: t.width as u64, height: t.height as u64, depth: 1 } }
    let _ = objc.msg_get_bytes(t.image as usize, sel("getBytes:bytesPerRow:fromRegion:mipmapLevel:\0"), dst, (t.width * t.texel) as usize, r, 0)
}

pub fn texture_free_on(device: u64, t: Tex) {
    let _ = device
    objc.release(t.image as usize)
}

// Draws render into t from here on (std.gpu's target, docs/gpu.md §10.8),
// retained while it is the target; a u32 texture is refused (a fragment
// stage writes a float colour). The render encoder open ends.
pub fn target(d: &mut Device, t: &Tex) -> bool {
    if t.format == PIXEL_R32UINT {
        return false
    }
    end_pass(d)
    objc.release(d.tgt)
    d.tgt = objc.retain(t.image as usize)
    d.tgt_fmt = t.format
    d.tgt_frame = 0
    true
}

pub fn target_window(d: &mut Device) {
    end_pass(d)
    objc.release(d.tgt)
    d.tgt = 0
}

pub fn sampler(d: &Device, linear: bool) -> Result<u64, Error> {
    let desc = objc.new("MTLSamplerDescriptor\0")
    let f: usize = if linear { 1 } else { 0 }
    let _ = msg1(desc, sel("setMinFilter:\0"), f)
    let _ = msg1(desc, sel("setMagFilter:\0"), f)
    let _ = msg1(desc, sel("setSAddressMode:\0"), 0)   // ClampToEdge
    let _ = msg1(desc, sel("setTAddressMode:\0"), 0)
    let s = msg1(d.dev, sel("newSamplerStateWithDescriptor:\0"), desc)
    objc.release(desc)
    if s == 0 {
        return Err(Error.NoMemory)
    }
    Ok(s as u64)
}

pub fn sampler_free_on(device: u64, smp: u64) {
    let _ = device
    objc.release(smp as usize)
}

// ---- shaders ---------------------------------------------------------------------------

// The OS compiles src (the msl engine's MSL, zero-terminated) with fast
// math off: MTLMathModeSafe and precise functions where the OS has them
// (macOS 15), else fastMathEnabled = NO. Each stage's function by its
// entry's name in names; a compute stage's pipeline state at once.
pub fn prog_load(d: &mut Device, src: &[u8], names: &[u8], stages: &[Stage], bkinds: &[u8], push: u32) -> Result<Prog, Error> {
    let opts = objc.new("MTLCompileOptions\0")
    if objc.yes(objc.msg1_bool(opts, sel("respondsToSelector:\0"), sel("setMathMode:\0"))) {
        let _ = msg1(opts, sel("setMathMode:\0"), 0)                    // MTLMathModeSafe
        let _ = msg1(opts, sel("setMathFloatingPointFunctions:\0"), 1)  // Precise
    } else {
        let _ = msg1(opts, sel("setFastMathEnabled:\0"), 0)
    }
    let text = objc.string(host.addr(src))
    var err: usize = 0
    let lib = msg3(d.dev, sel("newLibraryWithSource:options:error:\0"), text, opts, host.addr_of(&err))
    objc.release(text)
    objc.release(opts)
    if lib == 0 {
        say(msg(err, sel("localizedDescription\0")))
        return Err(Error.Pipeline)
    }
    var p = Prog {
        lib: lib,
        fns: [0; 8],
        kinds: [0; 8],
        pipes: [0; 8],
        wg: [0; 8],
        gkeys: [0; 16],
        gpipes: [0; 16],
        ngpipes: 0,
        nstages: stages.len() as u32,
        bkinds: [0; 16],
        nbind: bkinds.len() as u32,
        push: push,
        bufs: [0; 16],
        offs: [0; 16],
        lens: [0; 16],
        push_data: [0; 4096],
        mark: 1 + 8 * (d.nprogs % 31),
    }
    d.nprogs += 1
    for i in 0..bkinds.len() {
        p.bkinds[i] = bkinds[i]
    }
    for s in 0..stages.len() {
        let st = &stages[s]
        let name = objc.string(host.addr(names) + st.name as usize)
        let f = msg1(lib, sel("newFunctionWithName:\0"), name)
        objc.release(name)
        if f == 0 {
            return Err(Error.Pipeline)
        }
        p.fns[s] = f
        p.kinds[s] = st.kind
        p.wg[s] = st.workgroup
        if st.kind == S_COMPUTE {
            var e2: usize = 0
            p.pipes[s] = msg2(d.dev, sel("newComputePipelineStateWithFunction:error:\0"), f, host.addr_of(&e2))
            if p.pipes[s] == 0 {
                say(msg(e2, sel("localizedDescription\0")))
                return Err(Error.Pipeline)
            }
            // the threads a threadgroup of this kernel may have, as the
            // device says for its pipeline (registers, its threadgroup
            // memory): fewer than the stage's workgroup is a refusal here
            let most = msg(p.pipes[s], sel("maxTotalThreadsPerThreadgroup\0")) as u32
            if most < st.workgroup {
                var e = stdio.stderr()
                let _ = sink.print(&mut e, "mote: gpu.metal: stage {} has a workgroup of {}, and this device runs at most {} threads a threadgroup of it\n", s, st.workgroup, most)
                return Err(Error.Pipeline)
            }
        }
    }
    Ok(p)
}

pub fn prog_free(d: &Device, p: Prog) {
    let _ = d
    for s in 0..p.nstages {
        objc.release(p.pipes[s as usize])
        objc.release(p.fns[s as usize])
    }
    for g in 0..p.ngpipes {
        objc.release(p.gpipes[g as usize])
    }
    objc.release(p.lib)
}

pub fn stage_mark(p: &Prog, k: u32) -> u8 { p.mark + k as u8 }

// A render pipeline state for (vertex, fragment, topology class, blend,
// the target's pixel format), made at its first draw and kept: blending as
// gpu.vulkan's (1: alpha, 2: additive), the depth attachment's format
// (every pass has one, §10.8), a point list's topology class.
fn gpipe(d: &Device, p: &mut Prog, vs: u32, fs: u32, topology: u32, blend: u32, fmt: u32) -> usize {
    let key = vs | fs << 4 | topology << 8 | blend << 12 | fmt << 16
    for i in 0..p.ngpipes {
        if p.gkeys[i as usize] == key {
            return p.gpipes[i as usize]
        }
    }
    let desc = objc.new("MTLRenderPipelineDescriptor\0")
    let _ = msg1(desc, sel("setVertexFunction:\0"), p.fns[vs as usize])
    let _ = msg1(desc, sel("setFragmentFunction:\0"), p.fns[fs as usize])
    let _ = msg1(desc, sel("setDepthAttachmentPixelFormat:\0"), PIXEL_DEPTH32F)
    let _ = d
    let ca = msg1(msg(desc, sel("colorAttachments\0")), sel("objectAtIndexedSubscript:\0"), 0)
    let _ = msg1(ca, sel("setPixelFormat:\0"), fmt as usize)
    if blend != 0 {
        let _ = msg1(ca, sel("setBlendingEnabled:\0"), 1)
        let _ = msg1(ca, sel("setSourceRGBBlendFactor:\0"), 4)                             // SourceAlpha
        let _ = msg1(ca, sel("setDestinationRGBBlendFactor:\0"), if blend == 2 { 1 } else { 5 })   // One, OneMinusSourceAlpha
        let _ = msg1(ca, sel("setSourceAlphaBlendFactor:\0"), 1)
        let _ = msg1(ca, sel("setDestinationAlphaBlendFactor:\0"), 0)
    }
    var err: usize = 0
    let pipe = msg2(d.dev, sel("newRenderPipelineStateWithDescriptor:error:\0"), desc, host.addr_of(&err))
    objc.release(desc)
    if pipe == 0 {
        say(msg(err, sel("localizedDescription\0")))
        fail(-3)
    }
    if p.ngpipes as usize >= 16 {
        fail(-3)
    }
    p.gkeys[p.ngpipes as usize] = key
    p.gpipes[p.ngpipes as usize] = pipe
    p.ngpipes += 1
    pipe
}

// ---- binding ---------------------------------------------------------------------------

// A uniform's n bytes at src into the frame's ring, at an offset of its own.
pub fn bind_uniform(d: &mut Device, p: &mut Prog, slot: u32, src: usize, n: u64) {
    begin(d)
    let f = &mut d.frames[d.cur]
    let off = (f.uoff + UBO_ALIGN - 1) / UBO_ALIGN * UBO_ALIGN
    if off + n > RING {
        fail(-2)
    }
    let _ = memcpy(f.ring_addr + off as usize, src, n as usize)
    f.uoff = off + n
    p.bufs[slot as usize] = f.ring
    p.offs[slot as usize] = off
}

pub fn bind_storage(p: &mut Prog, slot: u32, b: &Buf) {
    p.bufs[slot as usize] = b.buffer as usize
    p.offs[slot as usize] = 0
    p.lens[slot as usize] = b.bytes as u32
}

pub fn bind_texture(p: &mut Prog, slot: u32, t: &Tex) {
    p.bufs[slot as usize] = t.image as usize
}

pub fn bind_sampler(p: &mut Prog, slot: u32, smp: u64) {
    p.bufs[slot as usize] = smp as usize
}

pub fn bind_push(p: &mut Prog, src: usize, n: u32) {
    let _ = memcpy(host.addr_of(&p.push_data), src, n as usize)
}

// What is bound, set on encoder enc for one stage: where is 0 for a
// compute encoder, 1 the vertex stage's, 2 the fragment stage's.
fn set_all(enc: usize, p: &Prog, at: u32) {
    let (sb, sx, st, ss) = match at {
        0 => ("setBuffer:offset:atIndex:\0", "setBytes:length:atIndex:\0", "setTexture:atIndex:\0", "setSamplerState:atIndex:\0"),
        1 => ("setVertexBuffer:offset:atIndex:\0", "setVertexBytes:length:atIndex:\0", "setVertexTexture:atIndex:\0", "setVertexSamplerState:atIndex:\0"),
        _ => ("setFragmentBuffer:offset:atIndex:\0", "setFragmentBytes:length:atIndex:\0", "setFragmentTexture:atIndex:\0", "setFragmentSamplerState:atIndex:\0"),
    }
    let s_buf = sel(sb)
    for i in 0..p.nbind {
        let k = i as usize
        let o = p.bufs[k]
        if o == 0 {
            continue
        }
        match p.bkinds[k] {
            1 | 2 => {
                let _ = msg3(enc, s_buf, o, p.offs[k] as usize, k)
            }
            3 => {
                let _ = msg2(enc, sel(st), o, k)
            }
            4 => {
                let _ = msg2(enc, sel(ss), o, k)
            }
            _ => {}
        }
    }
    let _ = msg3(enc, sel(sx), host.addr_of(&p.lens), 64, BUF_LEN)
    if p.push > 0 {
        let _ = msg3(enc, sel(sx), host.addr_of(&p.push_data), p.push as usize, BUF_PUSH)
    }
}

// ---- recording -------------------------------------------------------------------------

// Starts the current frame: its pool and command buffer, when it has none.
pub fn begin(d: &mut Device) {
    if d.recording {
        return
    }
    d.pool = objc.pool()
    let k = d.cur
    let cmd = objc.retain(msg(d.queue, sel("commandBuffer\0")))
    if cmd == 0 {
        fail(-4)
    }
    let f = &mut d.frames[k]
    f.cmd = cmd
    f.uoff = 0
    f.nq = 0
    d.recording = true
    d.cleared = false
    d.frame_no += 1
}

// The next timestamp's index in the frame's sample buffer, marked with
// what it follows (docs/gpu.md §7), or DONT_SAMPLE.
fn sample(d: &mut Device, mark: u8) -> usize {
    if !d.ts_ok {
        return DONT_SAMPLE
    }
    let f = &mut d.frames[d.cur]
    if f.nq >= SAMPLES {
        return DONT_SAMPLE
    }
    f.marks[f.nq as usize] = mark
    f.nq += 1
    (f.nq - 1) as usize
}

// The frame's first sample is its start: the start of its first encoder.
fn first_sample(d: &mut Device) -> usize {
    if d.ts_ok && d.frames[d.cur].nq == 0 { sample(d, 0) } else { DONT_SAMPLE }
}

// A dispatch: a compute encoder of its own (so that what one dispatch
// writes, the next reads), sampled at its end.
pub fn dispatch(d: &mut Device, p: &mut Prog, stage: u32, gx: u32, gy: u32, gz: u32) {
    begin(d)
    end_pass(d)
    let cmd = d.frames[d.cur].cmd
    var enc: usize = 0
    if d.ts_ok {
        let pd = msg(class("MTLComputePassDescriptor\0"), sel("computePassDescriptor\0"))
        let att = msg1(msg(pd, sel("sampleBufferAttachments\0")), sel("objectAtIndexedSubscript:\0"), 0)
        let _ = msg1(att, sel("setSampleBuffer:\0"), d.frames[d.cur].sbuf)
        let s0 = first_sample(d)
        let s1 = sample(d, p.mark + stage as u8)
        let _ = msg1(att, sel("setStartOfEncoderSampleIndex:\0"), s0)
        let _ = msg1(att, sel("setEndOfEncoderSampleIndex:\0"), s1)
        enc = msg1(cmd, sel("computeCommandEncoderWithDescriptor:\0"), pd)
    } else {
        enc = msg(cmd, sel("computeCommandEncoder\0"))
    }
    let _ = msg1(enc, sel("setComputePipelineState:\0"), p.pipes[stage as usize])
    set_all(enc, p, 0)
    let groups = MTLSize { width: gx as u64, height: gy as u64, depth: gz as u64 }
    let threads = MTLSize { width: p.wg[stage as usize] as u64, height: 1, depth: 1 }
    let _ = objc.msg_dispatch(enc, sel("dispatchThreadgroups:threadsPerThreadgroup:\0"), groups, threads)
    let _ = msg(enc, sel("endEncoding\0"))
}

// A draw into the target (the frame's drawable, or the texture of
// `target`), in the render encoder the frame's draws into it share (one is
// opened when none is: the first into a target clears it). depth: the
// depth test (less) and write, against the target's depth attachment.
pub fn draw(d: &mut Device, p: &mut Prog, vs: u32, fs: u32, instances: u32, vertices: u32, topology: u32, blend: u32, depth: u32) {
    begin(d)
    if d.enc == 0 && !begin_pass(d) {
        return
    }
    let fmt = if d.tgt != 0 { d.tgt_fmt } else { d.format }
    let pipe = gpipe(d, p, vs, fs, topology, blend, fmt)
    d.pass_mark = p.mark + vs as u8
    let enc = d.enc
    let _ = msg1(enc, sel("setRenderPipelineState:\0"), pipe)
    let _ = msg1(enc, sel("setDepthStencilState:\0"), if depth != 0 { d.ds_test } else { d.ds_none })
    set_all(enc, p, 1)
    set_all(enc, p, 2)
    let _ = msg4(enc, sel("drawPrimitives:vertexStart:vertexCount:instanceCount:\0"), topology as usize, 0, vertices as usize, instances as usize)
}

// The depth texture for a colour texture of w x h: made again when the
// size changed; whether its contents are tex's (else they are cleared).
fn depth_for(d: &mut Device, tex: usize, w: u32, h: u32) -> bool {
    if d.depth != 0 && d.depth_w == w && d.depth_h == h {
        let same = d.depth_for == tex
        d.depth_for = tex
        return same
    }
    objc.release(d.depth)
    let desc = msg4(class("MTLTextureDescriptor\0"), sel("texture2DDescriptorWithPixelFormat:width:height:mipmapped:\0"), PIXEL_DEPTH32F, w as usize, h as usize, 0)
    let _ = msg1(desc, sel("setUsage:\0"), USAGE_RENDER_TARGET)
    let _ = msg1(desc, sel("setStorageMode:\0"), STORAGE_PRIVATE)
    d.depth = msg1(d.dev, sel("newTextureWithDescriptor:\0"), desc)
    if d.depth == 0 {
        fail(-6)
    }
    d.depth_w = w
    d.depth_h = h
    d.depth_for = tex
    false
}

// A render encoder into the target: the texture of `target`, or the
// frame's drawable (once a frame; the layer's size read again, which
// follows the window's). The first pass into a target in a frame clears it
// black and its depth to 1; a later one loads what the frame drew. With
// neither a target nor a window the draw has nowhere to go: the program
// ends, saying so.
fn begin_pass(d: &mut Device) -> bool {
    var tex: usize = 0
    var clear = false
    if d.tgt != 0 {
        tex = d.tgt
        clear = d.tgt_frame != d.frame_no
        d.tgt_frame = d.frame_no
    } else {
        if d.layer == 0 {
            var e = stdio.stderr()
            let _ = stdio.write(&mut e, "mote: gpu.metal: a draw with nowhere to draw: the device has no window (open_compute) and no target (gpu.target)\n")
            fail(-7)
            return false
        }
        if d.drawable == 0 {
            let s = objc.msg_size(d.layer, sel("drawableSize\0"))
            if s.width >= 1.0 && s.height >= 1.0 {
                d.width = s.width as u32
                d.height = s.height as u32
            }
            d.drawable = msg(d.layer, sel("nextDrawable\0"))
            if d.drawable == 0 {
                return false
            }
        }
        tex = msg(d.drawable, sel("texture\0"))
        clear = !d.cleared
        d.cleared = true
    }
    let tw = msg(tex, sel("width\0")) as u32
    let th = msg(tex, sel("height\0")) as u32
    let kept = depth_for(d, tex, tw, th)
    let rpd = msg(class("MTLRenderPassDescriptor\0"), sel("renderPassDescriptor\0"))
    let ca = msg1(msg(rpd, sel("colorAttachments\0")), sel("objectAtIndexedSubscript:\0"), 0)
    let _ = msg1(ca, sel("setTexture:\0"), tex)
    let _ = msg1(ca, sel("setLoadAction:\0"), if clear { LOAD_CLEAR } else { LOAD_LOAD })
    let _ = msg1(ca, sel("setStoreAction:\0"), STORE_STORE)
    let _ = objc.msg_set_clear(ca, sel("setClearColor:\0"), MTLClearColor { red: 0.0, green: 0.0, blue: 0.0, alpha: 1.0 })
    let da = msg(rpd, sel("depthAttachment\0"))
    let _ = msg1(da, sel("setTexture:\0"), d.depth)
    let _ = msg1(da, sel("setLoadAction:\0"), if clear || !kept { LOAD_CLEAR } else { LOAD_LOAD })
    let _ = msg1(da, sel("setStoreAction:\0"), STORE_STORE)
    let _ = objc.msg_set_f64(da, sel("setClearDepth:\0"), 1.0)
    d.pass_tex = tex
    if d.ts_ok {
        let att = msg1(msg(rpd, sel("sampleBufferAttachments\0")), sel("objectAtIndexedSubscript:\0"), 0)
        let _ = msg1(att, sel("setSampleBuffer:\0"), d.frames[d.cur].sbuf)
        let s0 = first_sample(d)
        let _ = msg1(att, sel("setStartOfVertexSampleIndex:\0"), s0)
        let _ = msg1(att, sel("setEndOfVertexSampleIndex:\0"), DONT_SAMPLE)
        let _ = msg1(att, sel("setStartOfFragmentSampleIndex:\0"), DONT_SAMPLE)
        // the end's mark is the pass's last draw's: set when the pass ends
        let s1 = sample(d, 0xFF)
        let _ = msg1(att, sel("setEndOfFragmentSampleIndex:\0"), s1)
    }
    d.enc = msg1(d.frames[d.cur].cmd, sel("renderCommandEncoderWithDescriptor:\0"), rpd)
    d.enc != 0
}

// Ends the render encoder open, its end sample marked with its last draw's stage.
fn end_pass(d: &mut Device) {
    if d.enc == 0 {
        return
    }
    let _ = msg(d.enc, sel("endEncoding\0"))
    d.enc = 0
    d.pass_tex = 0
    let f = &mut d.frames[d.cur]
    if d.ts_ok && f.nq > 0 && f.marks[(f.nq - 1) as usize] == 0xFF {
        f.marks[(f.nq - 1) as usize] = d.pass_mark
    }
    d.pass_mark = 0xFF
}

// Ends and commits the frame (presenting its drawable when it has one);
// false when nothing was recorded.
fn end_submit(d: &mut Device, present: bool) -> bool {
    if !d.recording {
        return false
    }
    if present && d.layer != 0 && d.drawable == 0 {
        // a frame that drew nothing into the window still presents: a
        // cleared drawable
        end_pass(d)
        let t = d.tgt
        d.tgt = 0
        if begin_pass(d) {
            end_pass(d)
        }
        d.tgt = t
    }
    end_pass(d)
    let k = d.cur
    let cmd = d.frames[k].cmd
    if d.cap_want && d.drawable != 0 {
        copy_out(d)
    }
    if present && d.drawable != 0 {
        let _ = msg1(cmd, sel("presentDrawable:\0"), d.drawable)
    }
    let _ = msg(cmd, sel("commit\0"))
    d.frames[k].submitted = true
    d.recording = false
    d.drawable = 0
    objc.drain(d.pool)
    d.pool = 0
    true
}

// The commands recorded so far committed now, not waited for (std.gpu's
// flush, the handle's submit()): the frame goes on in a new command
// buffer of the same queue, which Metal runs after it, and frame_done
// checks the committed one too.
pub fn flush(d: &mut Device) {
    if !d.recording {
        return
    }
    end_pass(d)
    let k = d.cur
    if d.frames[k].nearly as usize >= 8 {
        // the oldest finished first
        let o = d.frames[k].early[0]
        let _ = msg(o, sel("waitUntilCompleted\0"))
        check_done(o)
        objc.release(o)
        for i in 1..8 {
            d.frames[k].early[i - 1] = d.frames[k].early[i]
        }
        d.frames[k].nearly = 7
    }
    let f = &mut d.frames[k]
    let _ = msg(f.cmd, sel("commit\0"))
    f.early[f.nearly as usize] = f.cmd
    f.nearly += 1
    f.cmd = objc.retain(msg(d.queue, sel("commandBuffer\0")))
    if f.cmd == 0 {
        fail(-4)
    }
}

// A command buffer that did not complete ends the program with its error
// (docs/gpu.md §5.6).
fn check_done(cmd: usize) {
    if msg(cmd, sel("status\0")) != STATUS_COMPLETED {
        say(msg(msg(cmd, sel("error\0")), sel("localizedDescription\0")))
        fail(-5)
    }
}

pub fn present_begin(d: &mut Device) {
    if !end_submit(d, true) {
        begin(d)
        let _ = end_submit(d, true)
    }
    d.cur = (d.cur + 1) % FRAMES
}

pub fn submit_begin(d: &mut Device) -> bool {
    let k = d.cur
    if !end_submit(d, false) {
        return false
    }
    d.cur = k
    true
}

// The command buffer the caller awaits before the current frame may be
// recorded again; 0 when it was never committed.
pub fn frame_fence(d: &Device) -> u64 {
    if d.frames[d.cur].submitted { d.frames[d.cur].cmd as u64 } else { 0 }
}

// Waits on the spot for a frame's command buffer (the wait thread's call,
// docs/gpu.md §5.5). 0, or -1 when the GPU reported an error.
pub fn wait_fence(device: u64, fence: u64) -> i32 {
    let _ = device
    let _ = msg(fence as usize, sel("waitUntilCompleted\0"))
    if msg(fence as usize, sel("status\0")) == STATUS_COMPLETED { 0 } else { -1 }
}

// After the current frame's command buffer completed: its timestamps
// read back into the profile, the command buffer released.
pub fn frame_done(d: &mut Device) {
    let k = d.cur
    if !d.frames[k].submitted {
        return
    }
    d.frames[k].submitted = false
    let cmd = d.frames[k].cmd
    // the command buffers a flush committed before it (finished before it)
    for i in 0..d.frames[k].nearly {
        let o = d.frames[k].early[i as usize]
        check_done(o)
        objc.release(o)
    }
    d.frames[k].nearly = 0
    check_done(cmd)
    if d.cap_done && k == d.cap_frame {
        d.cap_done = false
        d.cap_ready = true
    }
    let n = d.frames[k].nq
    if d.ts_ok && n > 1 {
        // GPU timestamps in ns on Apple silicon (sampleTimestamps' CPU and GPU clocks agree)
        let p = objc.pool()
        let data = objc.msg_range(d.frames[k].sbuf, sel("resolveCounterRange:\0"), NSRange { location: 0, length: n as u64 })
        if data != 0 && msg(data, sel("length\0")) >= 8 * n as usize {
            let a = msg(data, sel("bytes\0"))
            var t0: u64 = 0
            var ok = true
            for i in 0..n {
                let t = host.mem_word(a + 8 * i as usize) as u64
                if t == 0xFFFF_FFFF_FFFF_FFFF {
                    ok = false
                }
                if i == 0 {
                    t0 = t
                }
                d.last_ns[i as usize] = if t >= t0 { t - t0 } else { 0 }
                d.last_marks[i as usize] = d.frames[k].marks[i as usize]
            }
            d.last_n = if ok { n } else { 0 }
        }
        objc.drain(p)
    }
    objc.release(cmd)
    d.frames[k].cmd = 0
}

pub fn last_profile(d: &Device, ns: &mut [u64; 64], marks: &mut [u8; 64]) -> u32 {
    for i in 0..d.last_n {
        ns[i as usize] = d.last_ns[i as usize]
        marks[i as usize] = d.last_marks[i as usize]
    }
    d.last_n
}

// ---- capture (docs/gpu.md §5.7) ----------------------------------------------------------

pub fn capture(d: &mut Device) -> bool {
    if d.cap.buffer == 0 {
        match buffer(d, 4 * d.width as u64 * d.height as u64, 0) {
            Ok(b) => {
                d.cap = b
            }
            Err(_) => return false,
        }
    }
    d.cap_want = true
    d.cap_done = false
    d.cap_ready = false
    true
}

// The drawable's pixels into the capture buffer, by a blit encoder after
// the frame's draws.
fn copy_out(d: &mut Device) {
    let cmd = d.frames[d.cur].cmd
    let tex = msg(d.drawable, sel("texture\0"))
    // the window may have been resized since capture made the buffer
    let need = 4 * d.width as u64 * d.height as u64
    if d.cap.bytes < need {
        objc.release(d.cap.buffer as usize)
        d.cap = match buffer(d, need, 0) {
            Ok(b) => b,
            Err(_) => {
                fail(-2)
                return
            }
        }
    }
    let blit = msg(cmd, sel("blitCommandEncoder\0"))
    let w = d.width as u64
    let _ = objc.msg_blit(blit, sel("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:\0"), tex, 0, 0, MTLOrigin { x: 0, y: 0, z: 0 }, MTLSize { width: w, height: d.height as u64, depth: 1 }, d.cap.buffer as usize, 0, 4 * w as usize, 4 * w as usize * d.height as usize)
    let _ = msg(blit, sel("endEncoding\0"))
    d.cap_want = false
    d.cap_done = true
    d.cap_frame = d.cur
}

pub fn captured(d: &Device) -> usize {
    if d.cap_ready { d.cap.addr } else { 0 }
}
