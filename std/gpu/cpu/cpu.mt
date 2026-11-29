// gpu.cpu: std.gpu's backend for the CPU-lanes engine on a host (docs/gpu.md
// §11). It gives the functions and types of the backend interface
// (docs/gpu.md §5.1) with no device: a buffer and a texture are memory of
// this process (an anonymous map, zeroed), mapped for their life as a GPU
// backend's are, and what a shader does with them the CPU-lanes engine's
// kernels do on the spot, through the buffers' slices (gpu.values_mut). So a
// program written for a GPU engine, std.gpu's buffers bound by name, runs
// unchanged with [shader] engine = "cpu_lanes", under mote test, and on a
// host with no GPU: open_compute opens this device, a submit or a present
// has nothing to wait for (a dispatch has finished when it returns,
// docs/shader.md §14), and a draw is the engine's compile-time refusal
// (docs/shader.md §12.6), never a call here.

use hal.host
use os.sys

pub const ENGINE: u8 = 3             // gpu.ENGINE_CPU (docs/gpu.md §11)

pub enum Error {
    NoLoader,        // (a GPU backend's: no driver)
    NoDevice,        // (a GPU backend's)
    NoMemory,        // the OS refused a buffer's or a texture's memory
    Surface,         // (a GPU backend's)
    Swapchain,       // (a GPU backend's)
    Pipeline,        // (a GPU backend's)
    Vulkan(i32),     // (gpu.vulkan's; never here)
}

// What a window gives a device: nothing here.
pub struct Wsi {
    pub ext_addr: usize,
    pub ext_count: u32,
}

pub affine struct Device {
    width: u32,
    height: u32,
    frame_no: u64,
    recorded: bool,
}

// A buffer: bytes of this process's memory at addr.
pub struct Buf {
    pub buffer: u64,
    pub memory: u64,
    pub addr: usize,
    pub bytes: u64,
}

pub struct Tex {
    pub image: u64,      // its memory's address
    pub format: u32,     // its VkFormat (std.gpu's names)
    pub width: u32,
    pub height: u32,
    pub texel: u32,
}

fn fail(r: i32) {
    let e: Result<(), i32> = Err(r)
    e.unwrap()
}

// A map's bytes: whole pages (a zero-length buffer still has one).
fn pages(n: u64) -> usize {
    let p: u64 = 16384
    (((if n == 0 { 1 } else { n }) + p - 1) / p * p) as usize
}

pub fn create_instance(wsi: &Wsi) -> Result<u64, Error> {
    let _ = wsi
    Ok(0)
}

// The device: nothing to open. A window's surface is not drawn to (the
// CPU-lanes engine draws nothing).
pub fn open(instance: u64, surface: u64, prof: bool) -> Result<Device, Error> {
    let _ = instance
    let _ = surface
    let _ = prof
    Ok(Device { width: 0, height: 0, frame_no: 0, recorded: false })
}

pub fn close(d: Device) {
    let Device { width, height, frame_no, recorded } = d
    let _ = width
    let _ = height
    let _ = frame_no
    let _ = recorded
}

pub fn swapchain(d: &mut Device, width: u32, height: u32) -> Result<(), Error> {
    d.width = width
    d.height = height
    Ok(())
}

pub fn size(d: &Device) -> (u32, u32) { (d.width, d.height) }

pub fn format(d: &Device) -> u32 {
    let _ = d
    44      // VK_FORMAT_B8G8R8A8_UNORM, as the others' windows
}

pub fn device_handle(d: &Device) -> u64 {
    let _ = d
    1
}

pub fn frame_number(d: &Device) -> u64 { d.frame_no }

// ---- buffers ------------------------------------------------------------------------

pub fn buffer(d: &Device, bytes: u64, usage: u32) -> Result<Buf, Error> {
    let _ = d
    let _ = usage
    match sys.map_anon(pages(bytes)) {
        Ok(a) => Ok(Buf { buffer: a as u64, memory: 0, addr: a, bytes: bytes }),
        Err(_) => Err(Error.NoMemory),
    }
}

pub fn buffer_free_on(device: u64, b: Buf) {
    let _ = device
    let _ = sys.unmap_anon(b.addr, pages(b.bytes))
}

pub fn write(b: &Buf, off: u64, src: usize, n: u64) {
    copy(b.addr + off as usize, src, n as usize)
}

pub fn read(b: &Buf, off: u64, dst: usize, n: u64) {
    copy(dst, b.addr + off as usize, n as usize)
}

// n bytes from src to dst, through slices of the two (memory of this
// process, as the mapped views of a GPU backend's buffers are).
fn copy(dst: usize, src: usize, n: usize) {
    if n == 0 {
        return
    }
    var o: u8 = 0
    let s = host.view(&o, src, n)
    let t = host.view_mut(&mut o, dst, n)
    for i in 0..n {
        t[i] = s[i]
    }
}

// ---- textures and samplers -------------------------------------------------------------

pub fn texture(d: &Device, width: u32, height: u32, format: u32, texel: u32) -> Result<Tex, Error> {
    let _ = d
    let n = width as u64 * height as u64 * texel as u64
    match sys.map_anon(pages(n)) {
        Ok(a) => Ok(Tex { image: a as u64, format: format, width: width, height: height, texel: texel }),
        Err(_) => Err(Error.NoMemory),
    }
}

pub fn texture_write(d: &mut Device, t: &Tex, src: usize, n: u64) {
    let _ = d
    copy(t.image as usize, src, n as usize)
}

pub fn texture_read(d: &mut Device, t: &Tex, dst: usize, n: u64) {
    let _ = d
    copy(dst, t.image as usize, n as usize)
}

pub fn texture_free_on(device: u64, t: Tex) {
    let _ = device
    let _ = sys.unmap_anon(t.image as usize, pages(t.width as u64 * t.height as u64 * t.texel as u64))
}

pub fn sampler(d: &Device, linear: bool) -> Result<u64, Error> {
    let _ = d
    Ok(if linear { 2 } else { 1 })
}

pub fn sampler_free_on(device: u64, smp: u64) {
    let _ = device
    let _ = smp
}

// Draws go nowhere here (the engine refuses a draw at compile time): a
// render target is kept as a GPU backend keeps it, and nothing is drawn.
pub fn target(d: &mut Device, t: &Tex) -> bool {
    let _ = d
    let _ = t
    true
}

pub fn target_window(d: &mut Device) {
    let _ = d
}

// ---- the frame -------------------------------------------------------------------------

// What a dispatch did is done when it returns: a frame has nothing to
// submit or wait for.
pub fn flush(d: &mut Device) {
    let _ = d
}

pub fn present_begin(d: &mut Device) {
    d.frame_no += 1
}

pub fn submit_begin(d: &mut Device) -> bool {
    d.frame_no += 1
    false
}

pub fn frame_fence(d: &Device) -> u64 {
    let _ = d
    0
}

pub fn wait_fence(device: u64, fence: u64) -> i32 {
    let _ = device
    let _ = fence
    0
}

pub fn frame_done(d: &mut Device) {
    let _ = d
}

pub fn last_profile(d: &Device, ns: &mut [u64; 64], marks: &mut [u8; 64]) -> u32 {
    let _ = d
    let _ = ns
    let _ = marks
    0
}

pub fn capture(d: &mut Device) -> bool {
    let _ = d
    false
}

pub fn captured(d: &Device) -> usize {
    let _ = d
    0
}
