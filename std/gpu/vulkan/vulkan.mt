// gpu.vulkan: std.gpu's Vulkan backend (docs/gpu.md §5). It is the one
// place that calls Vulkan (gpu.vk); std.gpu's handle API (as `gpu.backend`
// when the program's engine is spirv) and the spirv engine's runtime reach
// the device through the functions below, which gpu.metal gives over Metal
// (docs/gpu.md §10).
//
// The model: one instance, one physical device (the first that has a queue
// family with graphics, compute and, with a surface, presentation; the
// manifest's queue preference picks among several), one queue, and
// FRAMES = 2 frames in flight. Each frame has its command buffer, its
// fence, its descriptor pool (reset when the frame is used again), a
// 64 KB uniform ring (each bind of a uniform appends to it, at a dynamic
// offset) and its timestamp queries. A frame is recorded by the first
// command after the last present or submit; `present` ends it, submits it
// and presents its swapchain image, then waits for the frame that will be
// recorded next (the one submitted FRAMES - 1 presents ago).
//
// Errors: what can fail at setup (no device, no memory, a refused
// pipeline) is a Result; a Vulkan error during a frame (a device lost) ends
// the program (`fail`), since no frame loop can go on from it.

use hal.host
use gpu.vk
use os.stdio

pub const FRAMES: usize = 2
pub const MAX_IMAGES: usize = 8
pub const RING: u64 = 65536          // a frame's uniform ring, bytes
pub const QUERIES: u32 = 64          // a frame's timestamp queries
pub const MAX_BINDINGS: usize = 16
pub const MAX_STAGES: usize = 8
pub const MAX_PIPES: usize = 8       // graphics pipelines of one shader (vertex, fragment, topology, blend)
pub const ENGINE: u8 = 1             // gpu.ENGINE_SPIRV (docs/gpu.md §10.1)

// A binding's kind, as the shader's binding table gives it (docs/gpu.md §4.2).
pub const K_UNIFORM: u8 = 1
pub const K_STORAGE: u8 = 2
pub const K_TEXTURE: u8 = 3
pub const K_SAMPLER: u8 = 4
pub const K_STORAGE_TEXTURE: u8 = 5

// A stage's kind.
pub const S_COMPUTE: u8 = 1
pub const S_VERTEX: u8 = 2
pub const S_FRAGMENT: u8 = 3

pub enum Error {
    NoLoader,        // vk.vkCreateInstance failed: no Vulkan driver (ICD) found
    NoDevice,        // no physical device with the queue it needs
    NoMemory,        // no memory type that is host-visible and coherent, or an allocation refused
    Surface,         // the window system gave no surface
    Swapchain,       // the surface has no format or swapchain Mote can use
    Pipeline,        // the driver refused a shader module or a pipeline
    Vulkan(i32),     // another vk.VkResult
}

pub struct Frame {
    cmd: u64,
    fence: u64,
    acquire: u64,     // semaphore: the swapchain image is ready
    pool: u64,        // descriptor pool, reset when the frame is recorded again
    ubuf: u64,
    umem: u64,
    umap: usize,      // the ring's mapped address
    uoff: u64,        // the next free byte of the ring
    nq: u32,          // timestamps written
    marks: [u8; 64],  // what each timestamp follows: 0 the frame's start, else the stage (docs/gpu.md §7)
    submitted: bool,
    used: [u64; 8],   // command buffers a flush submitted before cmd in this frame
    nused: u32,
    spare: [u64; 8],  // command buffers to record into after a flush
    nspare: u32,
}

pub affine struct Device {
    instance: u64,
    phys: u64,
    device: u64,
    queue: u64,
    family: u32,
    host_type: u32,    // the memory type every buffer uses: host-visible and coherent
    ubo_align: u64,
    ts_period: f32,    // ns per timestamp tick
    ts_ok: bool,
    surface: u64,
    swapchain: u64,
    format: u32,
    width: u32,
    height: u32,
    images: [u64; 8],
    views: [u64; 8],
    fbs: [u64; 8],
    done: [u64; 8],    // per swapchain image: rendering into it finished
    nimages: u32,
    pass: u64,
    cmdpool: u64,
    qpool: u64,
    frames: [Frame; 2],
    cur: usize,
    image: u32,
    recording: bool,
    in_pass: bool,
    acquired: bool,
    wrote: bool,       // a dispatch wrote storage since the last barrier
    frame_no: u64,
    nprogs: u8,        // shaders loaded: each takes 8 timestamp marks (docs/gpu.md §7)
    pass_mark: u8,     // the mark of the render pass's last draw
    // the profile (docs/gpu.md §7): the last frame's GPU times, per mark
    prof: bool,
    last_ns: [u64; 64],
    last_marks: [u8; 64],
    last_n: u32,
    // a frame copied out (docs/gpu.md §5.7): asked for, made, its buffer
    cap_want: bool,
    cap_done: bool,
    cap_frame: usize,
    cap_ready: bool,
    cap: Buf,
    // render passes by their key (docs/gpu.md §10.8): format | colour
    // loaded << 8 | depth loaded << 9 | into the window << 10
    passes: [u64; 16],
    pkeys: [u32; 16],
    npasses: u32,
    wdepth: Img,             // the window's depth image, the swapchain's size
    win_cleared: bool,       // the frame's image was cleared by a pass
    acq_waited: bool,        // a flush's submit waited for the acquired image
    // the render target (std.gpu's target): its texture, 0 the window
    tgt: u64,
    tgt_view: u64,
    tgt_fmt: u32,
    tgt_w: u32,
    tgt_h: u32,
    tgt_frame: u64,          // the frame that cleared it
    tfbs: [Tfb; 8],          // the framebuffers made for targets, each with its depth image
    ntfbs: u32,
}

// An image of the device's own (a depth attachment): its memory and view.
pub struct Img {
    image: u64,
    memory: u64,
    view: u64,
    width: u32,
    height: u32,
}

// A target's framebuffer: the texture's image it draws into, the depth
// image beside it.
pub struct Tfb {
    image: u64,
    fb: u64,
    depth: Img,
}

// A buffer: host-visible, coherent memory, mapped for its life.
pub struct Buf {
    pub buffer: u64,
    pub memory: u64,
    pub addr: usize,
    pub bytes: u64,
}

// A shader as the device holds it (docs/gpu.md §5.4).
pub struct Prog {
    set_layout: u64,
    layout: u64,
    modules: [u64; 8],
    kinds: [u8; 8],          // S_COMPUTE, S_VERTEX, S_FRAGMENT
    pipes: [u64; 8],         // a compute stage's pipeline
    gkeys: [u32; 8],         // a graphics pipeline's key: vs | fs << 4 | topology << 8 | blend << 12
    gpipes: [u64; 8],
    ngpipes: u32,
    nstages: u32,
    bkinds: [u8; 16],
    nbind: u32,
    push: u32,               // the push range's bytes, 0: none
    // what is bound now: a buffer per binding, a uniform's ring offset
    bufs: [u64; 16],
    ranges: [u64; 16],
    offs: [u32; 16],
    views: [u64; 16],
    samplers: [u64; 16],
    set: u64,                // the descriptor set of what is bound, 0 when a binding changed since
    frame_no: u64,           // the frame the set was allocated in
    push_data: [u8; 128],
    mark: u8,                // its first timestamp mark: stage k's is mark + k
}

// ---- small things --------------------------------------------------------------

extern "C" {
    fn memcpy(dst: usize, src: usize, n: usize) -> usize
}

// Ends the program: a Vulkan error in a frame (docs/gpu.md §5.6).
fn fail(r: i32) {
    let e: Result<(), i32> = Err(r)
    e.unwrap()
}

fn check(r: i32) {
    if r < 0 {
        fail(r)
    }
}

fn err(r: i32) -> Error {
    if r == -2 || r == -1 { Error.NoMemory } else { Error.Vulkan(r) }
}

static APP: [u8; 5] = "mote\0"
static EXT_PORTABILITY_ENUM: [u8; 31] = "VK_KHR_portability_enumeration\0"
static EXT_PORTABILITY_SUBSET: [u8; 26] = "VK_KHR_portability_subset\0"
static EXT_SWAPCHAIN: [u8; 17] = "VK_KHR_swapchain\0"
static MAIN: [u8; 5] = "main\0"
static EXT_LAYER_SETTINGS: [u8; 22] = "VK_EXT_layer_settings\0"
static LAYER_MOLTENVK: [u8; 9] = "MoltenVK\0"
static MVK_FAST_MATH: [u8; 29] = "MVK_CONFIG_FAST_MATH_ENABLED\0"

// Whether the zero-terminated name at a (an array the driver filled) is s.
fn name_is(a: usize, s: &[u8]) -> bool {
    var i: usize = 0
    while i < s.len() {
        if host.mem_u8(a + i) != s[i] {
            return false
        }
        if s[i] == 0 {
            return true
        }
        i += 1
    }
    true
}

// ---- the instance and the device ---------------------------------------------------

// What the window system needs of the instance: its extension names (an
// array of C strings and its length), the surface it makes for an
// instance, and its size in pixels. std.gpu's Surface trait gives these.
pub struct Wsi {
    pub ext_addr: usize,
    pub ext_count: u32,
}

fn instance_extensions(wsi: &Wsi, names: &mut [usize; 16]) -> u32 {
    var n: u32 = 0
    var i: u32 = 0
    while i < wsi.ext_count && n < 15 {
        names[n as usize] = host.mem_word(wsi.ext_addr + 8 * i as usize)
        n += 1
        i += 1
    }
    // the loader lists MoltenVK only to an instance that enumerates
    // portability drivers (docs/gpu.md §5.1)
    if has_instance_extension(&EXT_PORTABILITY_ENUM) {
        names[n as usize] = host.addr(&EXT_PORTABILITY_ENUM)
        n += 1
    }
    n
}

fn has_instance_extension(s: &[u8]) -> bool {
    var n: u32 = 0
    let _ = vk.vkEnumerateInstanceExtensionProperties(0, &mut n, 0)
    var props: [vk.VkExtensionProperties; 64] = undefined
    if n > 64 {
        n = 64
    }
    let _ = vk.vkEnumerateInstanceExtensionProperties(0, &mut n, host.addr_of(&props))
    for i in 0..n {
        if name_is(host.addr_of(&props[i as usize].extensionName), s) {
            return true
        }
    }
    false
}

fn has_device_extension(phys: u64, s: &[u8]) -> bool {
    var n: u32 = 0
    let _ = vk.vkEnumerateDeviceExtensionProperties(phys, 0, &mut n, 0)
    var props: [vk.VkExtensionProperties; 256] = undefined
    if n > 256 {
        n = 256
    }
    let _ = vk.vkEnumerateDeviceExtensionProperties(phys, 0, &mut n, host.addr_of(&props))
    for i in 0..n {
        if name_is(host.addr_of(&props[i as usize].extensionName), s) {
            return true
        }
    }
    false
}

pub fn create_instance(wsi: &Wsi) -> Result<u64, Error> {
    var names: [usize; 16] = [0; 16]
    var n = instance_extensions(wsi, &mut names)
    let portability = has_instance_extension(&EXT_PORTABILITY_ENUM)
    // MoltenVK compiles the MSL it makes of a module with fast math unless
    // told otherwise, which a lane's exact arithmetic cannot have
    // (docs/shader.md §7.1; a NoContraction product would lose the sign of
    // a zero, a division an ulp): MVK_CONFIG_FAST_MATH_ENABLED = 0 by
    // VK_EXT_layer_settings, where the loader offers it (docs/gpu.md §5.1)
    let off: u32 = 0
    let setting = vk.VkLayerSettingEXT {
        pLayerName: host.addr(&LAYER_MOLTENVK),
        pSettingName: host.addr(&MVK_FAST_MATH),
        type_: vk.VK_LAYER_SETTING_TYPE_UINT32_EXT,
        valueCount: 1,
        pValues: host.addr_of(&off),
    }
    let settings = vk.VkLayerSettingsCreateInfoEXT {
        sType: vk.VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT,
        pNext: 0,
        settingCount: 1,
        pSettings: host.addr_of(&setting),
    }
    let layered = portability && has_instance_extension(&EXT_LAYER_SETTINGS) && n < 16
    if layered {
        names[n as usize] = host.addr(&EXT_LAYER_SETTINGS)
        n += 1
    }
    let app = vk.VkApplicationInfo {
        sType: vk.VK_STRUCTURE_TYPE_APPLICATION_INFO,
        pNext: 0,
        pApplicationName: host.addr(&APP),
        applicationVersion: 1,
        pEngineName: host.addr(&APP),
        engineVersion: 1,
        apiVersion: vk.VK_API_VERSION_1_2,
    }
    let info = vk.VkInstanceCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        pNext: if layered { host.addr_of(&settings) } else { 0 },
        flags: if portability { vk.VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR } else { 0 },
        pApplicationInfo: host.addr_of(&app),
        enabledLayerCount: 0,
        ppEnabledLayerNames: 0,
        enabledExtensionCount: n,
        ppEnabledExtensionNames: host.addr_of(&names),
    }
    var inst: u64 = 0
    let r = vk.vkCreateInstance(&info, 0, &mut inst)
    if r != vk.VK_SUCCESS {
        return Err(Error.NoLoader)
    }
    Ok(inst)
}

// The device of instance (and surface, 0 for none): the first physical
// device with a queue family that has graphics and compute (and can
// present to the surface), discrete GPUs before integrated ones before
// the rest when `prefer` is 0, as std.gpu's manifest preference says.
pub fn open(instance: u64, surface: u64, prof: bool) -> Result<Device, Error> {
    var n: u32 = 8
    var devs: [u64; 8] = [0; 8]
    let _ = vk.vkEnumeratePhysicalDevices(instance, &mut n, host.addr_of(&devs))
    var best: u64 = 0
    var best_family: u32 = 0
    var best_rank: u32 = 0
    for i in 0..n {
        let pd = devs[i as usize]
        var nf: u32 = 16
        var fams: [vk.VkQueueFamilyProperties; 16] = undefined
        vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &mut nf, host.addr_of(&fams))
        var props: vk.VkPhysicalDeviceProperties = undefined
        vk.vkGetPhysicalDeviceProperties(pd, host.addr_of(&props))
        // discrete 2, integrated 1, virtual 3, cpu 4
        let rank: u32 = if props.deviceType == 2 { 4 } else if props.deviceType == 1 { 3 } else if props.deviceType == 4 { 1 } else { 2 }
        for f in 0..nf {
            let want = vk.VK_QUEUE_GRAPHICS_BIT | vk.VK_QUEUE_COMPUTE_BIT
            if fams[f as usize].queueFlags & want == want {
                var present: u32 = 1
                if surface != 0 {
                    present = 0
                    let _ = vk.vkGetPhysicalDeviceSurfaceSupportKHR(pd, f, surface, &mut present)
                }
                if present != 0 && rank > best_rank {
                    best = pd
                    best_family = f
                    best_rank = rank
                }
            }
        }
    }
    if best == 0 {
        return Err(Error.NoDevice)
    }
    var props: vk.VkPhysicalDeviceProperties = undefined
    vk.vkGetPhysicalDeviceProperties(best, host.addr_of(&props))
    var mem: vk.VkPhysicalDeviceMemoryProperties = undefined
    vk.vkGetPhysicalDeviceMemoryProperties(best, host.addr_of(&mem))
    let want = vk.VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | vk.VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
    var host_type: u32 = 0xFFFF_FFFF
    // device-local and host-visible first (unified memory, resizable BAR)
    for t in 0..mem.memoryTypeCount {
        let f = mem.memoryTypes[t as usize].propertyFlags
        if host_type == 0xFFFF_FFFF && f & want == want && f & vk.VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT != 0 {
            host_type = t
        }
    }
    for t in 0..mem.memoryTypeCount {
        if host_type == 0xFFFF_FFFF && mem.memoryTypes[t as usize].propertyFlags & want == want {
            host_type = t
        }
    }
    if host_type == 0xFFFF_FFFF {
        return Err(Error.NoMemory)
    }

    let prio: f32 = 1.0
    let qinfo = vk.VkDeviceQueueCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        queueFamilyIndex: best_family,
        queueCount: 1,
        pQueuePriorities: host.addr_of(&prio),
    }
    var exts: [usize; 4] = [0; 4]
    var next: u32 = 0
    if surface != 0 {
        exts[next as usize] = host.addr(&EXT_SWAPCHAIN)
        next += 1
    }
    // a portability implementation (MoltenVK) must be asked for by name
    if has_device_extension(best, &EXT_PORTABILITY_SUBSET) {
        exts[next as usize] = host.addr(&EXT_PORTABILITY_SUBSET)
        next += 1
    }
    // robustBufferAccess where the device has it: an index out of a
    // buffer's range reads 0 and writes nothing (docs/shader.md §7.4)
    var sup: [u32; 55] = [0; 55]
    vk.vkGetPhysicalDeviceFeatures(best, host.addr_of(&sup))
    var want: [u32; 55] = [0; 55]
    want[0] = sup[0]
    // a uniform block is the gpu layout's std430 (docs/shader.md §3.2): a
    // matrix or an array of vec2 there has a stride of 8, which a uniform
    // block takes with uniformBufferStandardLayout (Vulkan 1.2), asked for
    // where the device has it (docs/gpu.md §4.1)
    var ubo = vk.VkPhysicalDeviceUniformBufferStandardLayoutFeatures {
        sType: vk.VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES,
        pNext: 0,
        uniformBufferStandardLayout: 0,
    }
    var f2: vk.VkPhysicalDeviceFeatures2 = undefined
    f2.sType = vk.VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2
    f2.pNext = host.addr_of(&ubo)
    vk.vkGetPhysicalDeviceFeatures2(best, host.addr_of(&f2))
    let info = vk.VkDeviceCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        pNext: if ubo.uniformBufferStandardLayout != 0 { host.addr_of(&ubo) } else { 0 },
        flags: 0,
        queueCreateInfoCount: 1,
        pQueueCreateInfos: host.addr_of(&qinfo),
        enabledLayerCount: 0,
        ppEnabledLayerNames: 0,
        enabledExtensionCount: next,
        ppEnabledExtensionNames: host.addr_of(&exts),
        pEnabledFeatures: host.addr_of(&want),
    }
    var device: u64 = 0
    let r = vk.vkCreateDevice(best, &info, 0, &mut device)
    if r != vk.VK_SUCCESS {
        return Err(err(r))
    }
    var queue: u64 = 0
    vk.vkGetDeviceQueue(device, best_family, 0, &mut queue)
    let pinfo = vk.VkCommandPoolCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        pNext: 0,
        flags: vk.VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        queueFamilyIndex: best_family,
    }
    var cmdpool: u64 = 0
    check(vk.vkCreateCommandPool(device, &pinfo, 0, &mut cmdpool))
    let qinfo2 = vk.VkQueryPoolCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        pNext: 0,
        flags: 0,
        queryType: vk.VK_QUERY_TYPE_TIMESTAMP,
        queryCount: QUERIES * FRAMES as u32,
        pipelineStatistics: 0,
    }
    var qpool: u64 = 0
    let ts_ok = props.limits.timestampComputeAndGraphics != 0 && props.limits.timestampPeriod > 0.0
    if ts_ok {
        check(vk.vkCreateQueryPool(device, &qinfo2, 0, &mut qpool))
    }
    var d = Device {
        instance: instance,
        phys: best,
        device: device,
        queue: queue,
        family: best_family,
        host_type: host_type,
        ubo_align: props.limits.minUniformBufferOffsetAlignment,
        ts_period: props.limits.timestampPeriod,
        ts_ok: ts_ok,
        surface: surface,
        swapchain: 0,
        format: 0,
        width: 0,
        height: 0,
        images: [0; 8],
        views: [0; 8],
        fbs: [0; 8],
        done: [0; 8],
        nimages: 0,
        pass: 0,
        cmdpool: cmdpool,
        qpool: qpool,
        frames: [new_frame(); 2],
        cur: 0,
        image: 0,
        recording: false,
        in_pass: false,
        acquired: false,
        wrote: false,
        frame_no: 0,
        nprogs: 0,
        pass_mark: 0xFF,
        prof: prof,
        last_ns: [0; 64],
        last_marks: [0; 64],
        last_n: 0,
        cap_want: false,
        cap_done: false,
        cap_frame: 0,
        cap_ready: false,
        cap: Buf { buffer: 0, memory: 0, addr: 0, bytes: 0 },
        passes: [0; 16],
        pkeys: [0; 16],
        npasses: 0,
        wdepth: no_img(),
        win_cleared: false,
        acq_waited: false,
        tgt: 0,
        tgt_view: 0,
        tgt_fmt: 0,
        tgt_w: 0,
        tgt_h: 0,
        tgt_frame: 0,
        tfbs: [Tfb { image: 0, fb: 0, depth: no_img() }; 8],
        ntfbs: 0,
    }
    var bad: Option<Error> = None
    for k in 0..FRAMES {
        if bad.is_none() {
            if let Err(e) = make_frame(&mut d, k) {
                bad = Some(e)
            }
        }
    }
    match bad {
        Some(e) => {
            close(d)
            Err(e)
        }
        None => Ok(d),
    }
}

fn new_frame() -> Frame {
    Frame {
        cmd: 0,
        fence: 0,
        acquire: 0,
        pool: 0,
        ubuf: 0,
        umem: 0,
        umap: 0,
        uoff: 0,
        nq: 0,
        marks: [0; 64],
        submitted: false,
        used: [0; 8],
        nused: 0,
        spare: [0; 8],
        nspare: 0,
    }
}

fn no_img() -> Img { Img { image: 0, memory: 0, view: 0, width: 0, height: 0 } }

fn make_frame(d: &mut Device, k: usize) -> Result<(), Error> {
    let ainfo = vk.VkCommandBufferAllocateInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        pNext: 0,
        commandPool: d.cmdpool,
        level: vk.VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        commandBufferCount: 1,
    }
    var cmd: u64 = 0
    check(vk.vkAllocateCommandBuffers(d.device, &ainfo, host.addr_of(&cmd)))
    let finfo = vk.VkFenceCreateInfo { sType: vk.VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, pNext: 0, flags: 0 }
    var fence: u64 = 0
    check(vk.vkCreateFence(d.device, &finfo, 0, &mut fence))
    let sinfo = vk.VkSemaphoreCreateInfo { sType: vk.VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, pNext: 0, flags: 0 }
    var acquire: u64 = 0
    check(vk.vkCreateSemaphore(d.device, &sinfo, 0, &mut acquire))
    let sizes: [vk.VkDescriptorPoolSize; 5] = [
        vk.VkDescriptorPoolSize { type_: vk.VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, descriptorCount: 256 },
        vk.VkDescriptorPoolSize { type_: vk.VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, descriptorCount: 256 },
        vk.VkDescriptorPoolSize { type_: vk.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, descriptorCount: 64 },
        vk.VkDescriptorPoolSize { type_: vk.VK_DESCRIPTOR_TYPE_SAMPLER, descriptorCount: 64 },
        vk.VkDescriptorPoolSize { type_: vk.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, descriptorCount: 64 },
    ]
    let dinfo = vk.VkDescriptorPoolCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        pNext: 0,
        flags: 0,
        maxSets: 128,
        poolSizeCount: 5,
        pPoolSizes: host.addr_of(&sizes),
    }
    var pool: u64 = 0
    check(vk.vkCreateDescriptorPool(d.device, &dinfo, 0, &mut pool))
    let ring = buffer(d, RING, vk.VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)?
    let f = &mut d.frames[k]
    f.cmd = cmd
    f.fence = fence
    f.acquire = acquire
    f.pool = pool
    f.ubuf = ring.buffer
    f.umem = ring.memory
    f.umap = ring.addr
    Ok(())
}

// ---- buffers -----------------------------------------------------------------------

// A buffer of `bytes` with the usage bits, its memory host-visible and
// coherent, mapped.
pub fn buffer(d: &Device, bytes: u64, usage: u32) -> Result<Buf, Error> {
    let info = vk.VkBufferCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        pNext: 0,
        flags: 0,
        size: bytes,
        usage: usage | vk.VK_BUFFER_USAGE_TRANSFER_SRC_BIT | vk.VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        sharingMode: vk.VK_SHARING_MODE_EXCLUSIVE,
        queueFamilyIndexCount: 0,
        pQueueFamilyIndices: 0,
    }
    var b: u64 = 0
    let r = vk.vkCreateBuffer(d.device, &info, 0, &mut b)
    if r != vk.VK_SUCCESS {
        return Err(err(r))
    }
    var req: vk.VkMemoryRequirements = undefined
    vk.vkGetBufferMemoryRequirements(d.device, b, host.addr_of(&req))
    if req.memoryTypeBits & (1 << d.host_type) == 0 {
        vk.vkDestroyBuffer(d.device, b, 0)
        return Err(Error.NoMemory)
    }
    let ainfo = vk.VkMemoryAllocateInfo {
        sType: vk.VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext: 0,
        allocationSize: req.size,
        memoryTypeIndex: d.host_type,
    }
    var m: u64 = 0
    let r2 = vk.vkAllocateMemory(d.device, &ainfo, 0, &mut m)
    if r2 != vk.VK_SUCCESS {
        vk.vkDestroyBuffer(d.device, b, 0)
        return Err(err(r2))
    }
    check(vk.vkBindBufferMemory(d.device, b, m, 0))
    var addr: usize = 0
    check(vk.vkMapMemory(d.device, m, 0, vk.VK_WHOLE_SIZE, 0, host.addr_of(&addr)))
    Ok(Buf { buffer: b, memory: m, addr: addr, bytes: bytes })
}

pub fn buffer_free(d: &Device, b: Buf) { buffer_free_on(d.device, b) }

// The same, by the VkDevice the buffer was made on (std.gpu's Buffer keeps
// it, so that a buffer is released without the device at hand). The
// device waits for its queue first: a frame in flight may still use it.
pub fn buffer_free_on(device: u64, b: Buf) {
    let _ = vk.vkDeviceWaitIdle(device)
    vk.vkUnmapMemory(device, b.memory)
    vk.vkDestroyBuffer(device, b.buffer, 0)
    vk.vkFreeMemory(device, b.memory, 0)
}

// n bytes from src into the buffer at byte off.
pub fn write(b: &Buf, off: u64, src: usize, n: u64) {
    let _ = memcpy(b.addr + off as usize, src, n as usize)
}

// n bytes of the buffer at byte off into dst.
pub fn read(b: &Buf, off: u64, dst: usize, n: u64) {
    let _ = memcpy(dst, b.addr + off as usize, n as usize)
}

// ---- the swapchain -----------------------------------------------------------------

// The swapchain of the device's surface at width x height pixels (the
// surface's current extent wins when it states one), with its image
// views, the render pass that clears and presents, and a framebuffer
// per image.
pub fn swapchain(d: &mut Device, width: u32, height: u32) -> Result<(), Error> {
    var caps: vk.VkSurfaceCapabilitiesKHR = undefined
    check(vk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d.phys, d.surface, host.addr_of(&caps)))
    var nf: u32 = 32
    var formats: [vk.VkSurfaceFormatKHR; 32] = undefined
    let _ = vk.vkGetPhysicalDeviceSurfaceFormatsKHR(d.phys, d.surface, &mut nf, host.addr_of(&formats))
    if nf == 0 {
        return Err(Error.Swapchain)
    }
    var format = formats[0].format
    var space = formats[0].colorSpace
    for i in 0..nf {
        let f = formats[i as usize].format
        if f == vk.VK_FORMAT_B8G8R8A8_UNORM || f == vk.VK_FORMAT_R8G8B8A8_UNORM {
            format = f
            space = formats[i as usize].colorSpace
        }
    }
    var w = width
    var h = height
    if caps.currentExtent.width != 0xFFFF_FFFF {
        w = caps.currentExtent.width
        h = caps.currentExtent.height
    }
    var count = caps.minImageCount + 1
    if caps.maxImageCount != 0 && count > caps.maxImageCount {
        count = caps.maxImageCount
    }
    if count > MAX_IMAGES as u32 {
        count = MAX_IMAGES as u32
    }
    var alpha = vk.VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
    if caps.supportedCompositeAlpha & alpha == 0 {
        alpha = caps.supportedCompositeAlpha & (0 - caps.supportedCompositeAlpha)
    }
    let old = d.swapchain
    // a swapchain image that can be copied from, for capture
    var usage = vk.VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
    if caps.supportedUsageFlags & vk.VK_IMAGE_USAGE_TRANSFER_SRC_BIT != 0 {
        usage = usage | vk.VK_IMAGE_USAGE_TRANSFER_SRC_BIT
    }
    let info = vk.VkSwapchainCreateInfoKHR {
        sType: vk.VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        pNext: 0,
        flags: 0,
        surface: d.surface,
        minImageCount: count,
        imageFormat: format,
        imageColorSpace: space,
        imageExtent: vk.VkExtent2D { width: w, height: h },
        imageArrayLayers: 1,
        imageUsage: usage,
        imageSharingMode: vk.VK_SHARING_MODE_EXCLUSIVE,
        queueFamilyIndexCount: 0,
        pQueueFamilyIndices: 0,
        preTransform: caps.currentTransform,
        compositeAlpha: alpha,
        presentMode: vk.VK_PRESENT_MODE_FIFO_KHR,
        clipped: vk.VK_TRUE,
        oldSwapchain: old,
    }
    var sc: u64 = 0
    let r = vk.vkCreateSwapchainKHR(d.device, &info, 0, &mut sc)
    if r != vk.VK_SUCCESS {
        return Err(Error.Swapchain)
    }
    drop_images(d)
    if old != 0 {
        vk.vkDestroySwapchainKHR(d.device, old, 0)
    }
    d.swapchain = sc
    d.width = w
    d.height = h
    d.format = format
    d.pass = pass_for(d, format, false, false, true)?
    // the window's depth attachment (docs/gpu.md §10.8), the swapchain's size
    free_img(d.device, d.wdepth)
    d.wdepth = depth_img(d, w, h)?
    var ni: u32 = MAX_IMAGES as u32
    check(vk.vkGetSwapchainImagesKHR(d.device, sc, &mut ni, host.addr_of(&d.images)))
    d.nimages = ni
    for i in 0..ni {
        let k = i as usize
        let vinfo = vk.VkImageViewCreateInfo {
            sType: vk.VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            pNext: 0,
            flags: 0,
            image: d.images[k],
            viewType: vk.VK_IMAGE_VIEW_TYPE_2D,
            format: format,
            components: vk.VkComponentMapping { r: 0, g: 0, b: 0, a: 0 },
            subresourceRange: vk.VkImageSubresourceRange { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 },
        }
        check(vk.vkCreateImageView(d.device, &vinfo, 0, &mut d.views[k]))
        let att: [u64; 2] = [d.views[k], d.wdepth.view]
        let finfo = vk.VkFramebufferCreateInfo {
            sType: vk.VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            pNext: 0,
            flags: 0,
            renderPass: d.pass,
            attachmentCount: 2,
            pAttachments: host.addr_of(&att),
            width: w,
            height: h,
            layers: 1,
        }
        check(vk.vkCreateFramebuffer(d.device, &finfo, 0, &mut d.fbs[k]))
        let sinfo = vk.VkSemaphoreCreateInfo { sType: vk.VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, pNext: 0, flags: 0 }
        check(vk.vkCreateSemaphore(d.device, &sinfo, 0, &mut d.done[k]))
    }
    Ok(())
}

fn drop_images(d: &mut Device) {
    for i in 0..d.nimages {
        let k = i as usize
        vk.vkDestroyFramebuffer(d.device, d.fbs[k], 0)
        vk.vkDestroyImageView(d.device, d.views[k], 0)
        vk.vkDestroySemaphore(d.device, d.done[k], 0)
    }
    d.nimages = 0
}

// The render pass of a colour attachment of format and a D32 depth
// attachment (every pass has one, docs/gpu.md §10.8), each cleared (black,
// 1) or loaded, into the window (its image presented after) or a texture
// (GENERAL before and after, as every texture is): made once, kept. The
// passes of one format are compatible, so a pipeline made with one draws
// in any.
fn pass_for(d: &mut Device, format: u32, cload: bool, dload: bool, window: bool) -> Result<u64, Error> {
    let key = format | (if cload { 1 } else { 0 }) << 8 | (if dload { 1 } else { 0 }) << 9 | (if window { 1 } else { 0 }) << 10
    for i in 0..d.npasses {
        if d.pkeys[i as usize] == key {
            return Ok(d.passes[i as usize])
        }
    }
    if d.npasses as usize >= 16 {
        return Err(Error.Pipeline)
    }
    let cl = if window { vk.VK_IMAGE_LAYOUT_PRESENT_SRC_KHR } else { vk.VK_IMAGE_LAYOUT_GENERAL }
    let atts: [vk.VkAttachmentDescription; 2] = [
        vk.VkAttachmentDescription {
            flags: 0,
            format: format,
            samples: vk.VK_SAMPLE_COUNT_1_BIT,
            loadOp: if cload { vk.VK_ATTACHMENT_LOAD_OP_LOAD } else { vk.VK_ATTACHMENT_LOAD_OP_CLEAR },
            storeOp: vk.VK_ATTACHMENT_STORE_OP_STORE,
            stencilLoadOp: vk.VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            stencilStoreOp: vk.VK_ATTACHMENT_STORE_OP_DONT_CARE,
            initialLayout: if cload || !window { cl } else { vk.VK_IMAGE_LAYOUT_UNDEFINED },
            finalLayout: cl,
        },
        vk.VkAttachmentDescription {
            flags: 0,
            format: vk.VK_FORMAT_D32_SFLOAT,
            samples: vk.VK_SAMPLE_COUNT_1_BIT,
            loadOp: if dload { vk.VK_ATTACHMENT_LOAD_OP_LOAD } else { vk.VK_ATTACHMENT_LOAD_OP_CLEAR },
            storeOp: vk.VK_ATTACHMENT_STORE_OP_STORE,
            stencilLoadOp: vk.VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            stencilStoreOp: vk.VK_ATTACHMENT_STORE_OP_DONT_CARE,
            initialLayout: if dload { vk.VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } else { vk.VK_IMAGE_LAYOUT_UNDEFINED },
            finalLayout: vk.VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        },
    ]
    let cref = vk.VkAttachmentReference { attachment: 0, layout: if window { vk.VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } else { vk.VK_IMAGE_LAYOUT_GENERAL } }
    let dref = vk.VkAttachmentReference { attachment: 1, layout: vk.VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL }
    let sub = vk.VkSubpassDescription {
        flags: 0,
        pipelineBindPoint: vk.VK_PIPELINE_BIND_POINT_GRAPHICS,
        inputAttachmentCount: 0,
        pInputAttachments: 0,
        colorAttachmentCount: 1,
        pColorAttachments: host.addr_of(&cref),
        pResolveAttachments: 0,
        pDepthStencilAttachment: host.addr_of(&dref),
        preserveAttachmentCount: 0,
        pPreserveAttachments: 0,
    }
    // what came before (a dispatch's storage or texture writes, an earlier
    // pass, a texture's copy) is seen by the pass, and what the pass wrote
    // by what comes after (a dispatch, a sample, a copy out)
    let every = vk.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
    let wide = vk.VK_ACCESS_MEMORY_READ_BIT | vk.VK_ACCESS_MEMORY_WRITE_BIT
    let deps: [vk.VkSubpassDependency; 2] = [
        vk.VkSubpassDependency {
            srcSubpass: vk.VK_SUBPASS_EXTERNAL,
            dstSubpass: 0,
            srcStageMask: every,
            dstStageMask: every,
            srcAccessMask: wide,
            dstAccessMask: wide,
            dependencyFlags: 0,
        },
        vk.VkSubpassDependency {
            srcSubpass: 0,
            dstSubpass: vk.VK_SUBPASS_EXTERNAL,
            srcStageMask: every,
            dstStageMask: every,
            srcAccessMask: wide,
            dstAccessMask: wide,
            dependencyFlags: 0,
        },
    ]
    let info = vk.VkRenderPassCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        pNext: 0,
        flags: 0,
        attachmentCount: 2,
        pAttachments: host.addr_of(&atts),
        subpassCount: 1,
        pSubpasses: host.addr_of(&sub),
        dependencyCount: 2,
        pDependencies: host.addr_of(&deps),
    }
    var pass: u64 = 0
    let r = vk.vkCreateRenderPass(d.device, &info, 0, host.addr_of(&pass))
    if r != vk.VK_SUCCESS {
        return Err(Error.Pipeline)
    }
    d.pkeys[d.npasses as usize] = key
    d.passes[d.npasses as usize] = pass
    d.npasses += 1
    Ok(pass)
}

// An image of the device's memory with its view: w x h of format, for
// usage, its aspect.
fn make_img(d: &Device, w: u32, h: u32, format: u32, usage: u32, aspect: u32) -> Result<Img, Error> {
    let info = vk.VkImageCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        imageType: vk.VK_IMAGE_TYPE_2D,
        format: format,
        extent: vk.VkExtent3D { width: w, height: h, depth: 1 },
        mipLevels: 1,
        arrayLayers: 1,
        samples: vk.VK_SAMPLE_COUNT_1_BIT,
        tiling: vk.VK_IMAGE_TILING_OPTIMAL,
        usage: usage,
        sharingMode: vk.VK_SHARING_MODE_EXCLUSIVE,
        queueFamilyIndexCount: 0,
        pQueueFamilyIndices: 0,
        initialLayout: vk.VK_IMAGE_LAYOUT_UNDEFINED,
    }
    var img: u64 = 0
    if vk.vkCreateImage(d.device, &info, 0, &mut img) != vk.VK_SUCCESS {
        return Err(Error.NoMemory)
    }
    var req: vk.VkMemoryRequirements = undefined
    vk.vkGetImageMemoryRequirements(d.device, img, host.addr_of(&req))
    var mem_type = d.host_type
    if req.memoryTypeBits & (1 << mem_type) == 0 {
        // the first type the image may use
        var t: u32 = 0
        while t < 32 && req.memoryTypeBits & (1 << t) == 0 {
            t += 1
        }
        mem_type = t
    }
    let ainfo = vk.VkMemoryAllocateInfo {
        sType: vk.VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        pNext: 0,
        allocationSize: req.size,
        memoryTypeIndex: mem_type,
    }
    var m: u64 = 0
    if vk.vkAllocateMemory(d.device, &ainfo, 0, &mut m) != vk.VK_SUCCESS {
        vk.vkDestroyImage(d.device, img, 0)
        return Err(Error.NoMemory)
    }
    check(vk.vkBindImageMemory(d.device, img, m, 0))
    let vinfo = vk.VkImageViewCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        pNext: 0,
        flags: 0,
        image: img,
        viewType: vk.VK_IMAGE_VIEW_TYPE_2D,
        format: format,
        components: vk.VkComponentMapping { r: 0, g: 0, b: 0, a: 0 },
        subresourceRange: vk.VkImageSubresourceRange { aspectMask: aspect, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 },
    }
    var view: u64 = 0
    check(vk.vkCreateImageView(d.device, &vinfo, 0, &mut view))
    Ok(Img { image: img, memory: m, view: view, width: w, height: h })
}

fn depth_img(d: &Device, w: u32, h: u32) -> Result<Img, Error> {
    make_img(d, w, h, vk.VK_FORMAT_D32_SFLOAT, vk.VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, vk.VK_IMAGE_ASPECT_DEPTH_BIT)
}

fn free_img(device: u64, i: Img) {
    if i.image == 0 {
        return
    }
    vk.vkDestroyImageView(device, i.view, 0)
    vk.vkDestroyImage(device, i.image, 0)
    vk.vkFreeMemory(device, i.memory, 0)
}

// ---- shaders -----------------------------------------------------------------------

// What the spirv engine's Image says of a shader (docs/gpu.md §4.2):
// each stage's words at an offset of one array, its kind and entry name
// ("main" for all: one module per stage), the bindings' kinds in binding
// order, the push range.
pub struct Stage {
    pub kind: u8,
    pub first: u32,     // its first word in the Image's words
    pub len: u32,       // its words
}

pub fn prog_load(d: &mut Device, words: &[u32], stages: &[Stage], bkinds: &[u8], push: u32) -> Result<Prog, Error> {
    var binds: [vk.VkDescriptorSetLayoutBinding; 16] = undefined
    let nb = bkinds.len()
    for i in 0..nb {
        let k = bkinds[i]
        binds[i] = vk.VkDescriptorSetLayoutBinding {
            binding: i as u32,
            descriptorType: descriptor_type(k),
            descriptorCount: 1,
            stageFlags: vk.VK_SHADER_STAGE_ALL,
            pImmutableSamplers: 0,
        }
    }
    let linfo = vk.VkDescriptorSetLayoutCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        pNext: 0,
        flags: 0,
        bindingCount: nb as u32,
        pBindings: host.addr_of(&binds),
    }
    var set_layout: u64 = 0
    if vk.vkCreateDescriptorSetLayout(d.device, &linfo, 0, &mut set_layout) != vk.VK_SUCCESS {
        return Err(Error.Pipeline)
    }
    let range = vk.VkPushConstantRange { stageFlags: vk.VK_SHADER_STAGE_ALL, offset: 0, size: push }
    let pinfo = vk.VkPipelineLayoutCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        pNext: 0,
        flags: 0,
        setLayoutCount: 1,
        pSetLayouts: host.addr_of(&set_layout),
        pushConstantRangeCount: if push > 0 { 1 } else { 0 },
        pPushConstantRanges: host.addr_of(&range),
    }
    var layout: u64 = 0
    if vk.vkCreatePipelineLayout(d.device, &pinfo, 0, &mut layout) != vk.VK_SUCCESS {
        return Err(Error.Pipeline)
    }
    var p = Prog {
        set_layout: set_layout,
        layout: layout,
        modules: [0; 8],
        kinds: [0; 8],
        pipes: [0; 8],
        gkeys: [0; 8],
        gpipes: [0; 8],
        ngpipes: 0,
        nstages: stages.len() as u32,
        bkinds: [0; 16],
        nbind: nb as u32,
        push: push,
        bufs: [0; 16],
        ranges: [0; 16],
        offs: [0; 16],
        views: [0; 16],
        samplers: [0; 16],
        set: 0,
        frame_no: 0,
        push_data: [0; 128],
        mark: 1 + 8 * (d.nprogs % 31),
    }
    d.nprogs += 1
    for i in 0..nb {
        p.bkinds[i] = bkinds[i]
    }
    for s in 0..stages.len() {
        let st = &stages[s]
        let minfo = vk.VkShaderModuleCreateInfo {
            sType: vk.VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            pNext: 0,
            flags: 0,
            codeSize: 4 * st.len as usize,
            pCode: host.addr_of(&words[st.first as usize]),
        }
        if vk.vkCreateShaderModule(d.device, &minfo, 0, &mut p.modules[s]) != vk.VK_SUCCESS {
            return Err(Error.Pipeline)
        }
        p.kinds[s] = st.kind
        if st.kind == S_COMPUTE {
            let cinfo = vk.VkComputePipelineCreateInfo {
                sType: vk.VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                pNext: 0,
                flags: 0,
                stage: stage_info(vk.VK_SHADER_STAGE_COMPUTE_BIT, p.modules[s]),
                layout: layout,
                basePipelineHandle: 0,
                basePipelineIndex: -1,
            }
            if vk.vkCreateComputePipelines(d.device, 0, 1, host.addr_of(&cinfo), 0, host.addr_of(&p.pipes[s])) != vk.VK_SUCCESS {
                return Err(Error.Pipeline)
            }
        }
    }
    Ok(p)
}

pub fn prog_free(d: &Device, p: Prog) {
    let _ = vk.vkDeviceWaitIdle(d.device)
    for s in 0..p.nstages {
        let k = s as usize
        if p.pipes[k] != 0 {
            vk.vkDestroyPipeline(d.device, p.pipes[k], 0)
        }
        vk.vkDestroyShaderModule(d.device, p.modules[k], 0)
    }
    for g in 0..p.ngpipes {
        vk.vkDestroyPipeline(d.device, p.gpipes[g as usize], 0)
    }
    vk.vkDestroyPipelineLayout(d.device, p.layout, 0)
    vk.vkDestroyDescriptorSetLayout(d.device, p.set_layout, 0)
}

fn descriptor_type(k: u8) -> u32 {
    if k == K_UNIFORM {
        vk.VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
    } else if k == K_STORAGE {
        vk.VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
    } else if k == K_TEXTURE {
        vk.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
    } else if k == K_SAMPLER {
        vk.VK_DESCRIPTOR_TYPE_SAMPLER
    } else {
        vk.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
    }
}

fn stage_info(stage: u32, module: u64) -> vk.VkPipelineShaderStageCreateInfo {
    vk.VkPipelineShaderStageCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        stage: stage,
        module: module,
        pName: host.addr(&MAIN),
        pSpecializationInfo: 0,
    }
}

// The graphics pipeline of stages vs and fs (indices into the shader's
// stages), made at its first draw and kept.
fn gpipe(d: &mut Device, p: &mut Prog, vs: u32, fs: u32, topology: u32, blend: u32, depth: u32, format: u32) -> u64 {
    let key = vs | fs << 4 | topology << 8 | blend << 12 | depth << 14 | format << 16
    let pass = match pass_for(d, format, false, false, false) {
        Ok(x) => x,
        Err(_) => {
            fail(-3)
            0
        }
    }
    for g in 0..p.ngpipes {
        if p.gkeys[g as usize] == key {
            return p.gpipes[g as usize]
        }
    }
    let stages: [vk.VkPipelineShaderStageCreateInfo; 2] = [
        stage_info(vk.VK_SHADER_STAGE_VERTEX_BIT, p.modules[vs as usize]),
        stage_info(vk.VK_SHADER_STAGE_FRAGMENT_BIT, p.modules[fs as usize]),
    ]
    let vin = vk.VkPipelineVertexInputStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        vertexBindingDescriptionCount: 0,
        pVertexBindingDescriptions: 0,
        vertexAttributeDescriptionCount: 0,
        pVertexAttributeDescriptions: 0,
    }
    let ia = vk.VkPipelineInputAssemblyStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        topology: topology,
        // a strip may restart (no index buffer: nothing does); Metal has no
        // way to turn it off, so MoltenVK warns about false
        primitiveRestartEnable: if topology == 2 || topology == 4 { vk.VK_TRUE } else { vk.VK_FALSE },
    }
    let vp = vk.VkPipelineViewportStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        viewportCount: 1,
        pViewports: 0,
        scissorCount: 1,
        pScissors: 0,
    }
    let rs = vk.VkPipelineRasterizationStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        depthClampEnable: vk.VK_FALSE,
        rasterizerDiscardEnable: vk.VK_FALSE,
        polygonMode: vk.VK_POLYGON_MODE_FILL,
        cullMode: vk.VK_CULL_MODE_NONE,
        frontFace: vk.VK_FRONT_FACE_COUNTER_CLOCKWISE,
        depthBiasEnable: vk.VK_FALSE,
        depthBiasConstantFactor: 0.0,
        depthBiasClamp: 0.0,
        depthBiasSlopeFactor: 0.0,
        lineWidth: 1.0,
    }
    let ms = vk.VkPipelineMultisampleStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        rasterizationSamples: vk.VK_SAMPLE_COUNT_1_BIT,
        sampleShadingEnable: vk.VK_FALSE,
        minSampleShading: 0.0,
        pSampleMask: 0,
        alphaToCoverageEnable: vk.VK_FALSE,
        alphaToOneEnable: vk.VK_FALSE,
    }
    let att = vk.VkPipelineColorBlendAttachmentState {
        blendEnable: if blend != 0 { vk.VK_TRUE } else { vk.VK_FALSE },
        srcColorBlendFactor: vk.VK_BLEND_FACTOR_SRC_ALPHA,
        dstColorBlendFactor: if blend == 2 { vk.VK_BLEND_FACTOR_ONE } else { vk.VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA },
        colorBlendOp: vk.VK_BLEND_OP_ADD,
        srcAlphaBlendFactor: vk.VK_BLEND_FACTOR_ONE,
        dstAlphaBlendFactor: vk.VK_BLEND_FACTOR_ZERO,
        alphaBlendOp: vk.VK_BLEND_OP_ADD,
        colorWriteMask: vk.VK_COLOR_COMPONENT_R_BIT | vk.VK_COLOR_COMPONENT_G_BIT | vk.VK_COLOR_COMPONENT_B_BIT | vk.VK_COLOR_COMPONENT_A_BIT,
    }
    let cb = vk.VkPipelineColorBlendStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        logicOpEnable: vk.VK_FALSE,
        logicOp: 0,
        attachmentCount: 1,
        pAttachments: host.addr_of(&att),
        blendConstants: [0.0, 0.0, 0.0, 0.0],
    }
    // a draw with depth: tested (less) and written; without, neither
    let keep = vk.VkStencilOpState { failOp: 0, passOp: 0, depthFailOp: 0, compareOp: vk.VK_COMPARE_OP_ALWAYS, compareMask: 0, writeMask: 0, reference: 0 }
    let ds = vk.VkPipelineDepthStencilStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        depthTestEnable: if depth != 0 { vk.VK_TRUE } else { vk.VK_FALSE },
        depthWriteEnable: if depth != 0 { vk.VK_TRUE } else { vk.VK_FALSE },
        depthCompareOp: vk.VK_COMPARE_OP_LESS,
        depthBoundsTestEnable: vk.VK_FALSE,
        stencilTestEnable: vk.VK_FALSE,
        front: keep,
        back: keep,
        minDepthBounds: 0.0,
        maxDepthBounds: 1.0,
    }
    let dyn_states: [u32; 2] = [vk.VK_DYNAMIC_STATE_VIEWPORT, vk.VK_DYNAMIC_STATE_SCISSOR]
    let dy = vk.VkPipelineDynamicStateCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        dynamicStateCount: 2,
        pDynamicStates: host.addr_of(&dyn_states),
    }
    let info = vk.VkGraphicsPipelineCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        pNext: 0,
        flags: 0,
        stageCount: 2,
        pStages: host.addr_of(&stages),
        pVertexInputState: host.addr_of(&vin),
        pInputAssemblyState: host.addr_of(&ia),
        pTessellationState: 0,
        pViewportState: host.addr_of(&vp),
        pRasterizationState: host.addr_of(&rs),
        pMultisampleState: host.addr_of(&ms),
        pDepthStencilState: host.addr_of(&ds),
        pColorBlendState: host.addr_of(&cb),
        pDynamicState: host.addr_of(&dy),
        layout: p.layout,
        renderPass: pass,
        subpass: 0,
        basePipelineHandle: 0,
        basePipelineIndex: -1,
    }
    var pipe: u64 = 0
    check(vk.vkCreateGraphicsPipelines(d.device, 0, 1, host.addr_of(&info), 0, host.addr_of(&pipe)))
    if p.ngpipes < MAX_PIPES as u32 {
        p.gkeys[p.ngpipes as usize] = key
        p.gpipes[p.ngpipes as usize] = pipe
        p.ngpipes += 1
    }
    pipe
}

// ---- binding -------------------------------------------------------------------------

// Binding slot of the shader gets n bytes at src: a uniform's bytes go into
// the frame's ring, at the offset its dynamic descriptor names.
pub fn bind_uniform(d: &mut Device, p: &mut Prog, slot: u32, src: usize, n: u64) {
    begin(d)
    let f = &mut d.frames[d.cur]
    let a = d.ubo_align
    let off = (f.uoff + a - 1) / a * a
    if off + n > RING {
        fail(-2)
    }
    let _ = memcpy(f.umap + off as usize, src, n as usize)
    f.uoff = off + n
    let k = slot as usize
    if p.bufs[k] != f.ubuf || p.ranges[k] != n {
        p.set = 0
    }
    p.bufs[k] = f.ubuf
    p.ranges[k] = n
    p.offs[k] = off as u32
}

pub fn bind_storage(p: &mut Prog, slot: u32, b: &Buf) {
    let k = slot as usize
    if p.bufs[k] != b.buffer || p.ranges[k] != b.bytes {
        p.set = 0
    }
    p.bufs[k] = b.buffer
    p.ranges[k] = b.bytes
}

// A texture's view for binding slot (sampled or storage, as the shader
// declares it); a sampler for one.
pub fn bind_texture(p: &mut Prog, slot: u32, t: &Tex) {
    let k = slot as usize
    if p.views[k] != t.view {
        p.set = 0
    }
    p.views[k] = t.view
}

pub fn bind_sampler(p: &mut Prog, slot: u32, smp: u64) {
    let k = slot as usize
    if p.samplers[k] != smp {
        p.set = 0
    }
    p.samplers[k] = smp
}

pub fn bind_push(p: &mut Prog, src: usize, n: u32) {
    let _ = memcpy(host.addr_of(&p.push_data), src, n as usize)
}

// The descriptor set of what is bound, written into the frame's pool when
// a binding changed (or a new frame began), and bound for the pipeline.
fn bind_set(d: &mut Device, p: &mut Prog, point: u32) {
    if p.set == 0 || p.frame_no != d.frame_no {
        let f = &d.frames[d.cur]
        let ainfo = vk.VkDescriptorSetAllocateInfo {
            sType: vk.VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            pNext: 0,
            descriptorPool: f.pool,
            descriptorSetCount: 1,
            pSetLayouts: host.addr_of(&p.set_layout),
        }
        var set: u64 = 0
        check(vk.vkAllocateDescriptorSets(d.device, &ainfo, host.addr_of(&set)))
        var infos: [vk.VkDescriptorBufferInfo; 16] = undefined
        var images: [vk.VkDescriptorImageInfo; 16] = undefined
        var writes: [vk.VkWriteDescriptorSet; 16] = undefined
        for i in 0..p.nbind {
            let k = i as usize
            let kind = p.bkinds[k]
            let img = kind == K_TEXTURE || kind == K_SAMPLER || kind == K_STORAGE_TEXTURE
            infos[k] = vk.VkDescriptorBufferInfo { buffer: p.bufs[k], offset: 0, range: p.ranges[k] }
            images[k] = vk.VkDescriptorImageInfo { sampler: p.samplers[k], imageView: p.views[k], imageLayout: vk.VK_IMAGE_LAYOUT_GENERAL }
            writes[k] = vk.VkWriteDescriptorSet {
                sType: vk.VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                pNext: 0,
                dstSet: set,
                dstBinding: i,
                dstArrayElement: 0,
                descriptorCount: 1,
                descriptorType: descriptor_type(p.bkinds[k]),
                pImageInfo: if img { host.addr_of(&images[k]) } else { 0 },
                pBufferInfo: if img { 0 } else { host.addr_of(&infos[k]) },
                pTexelBufferView: 0,
            }
        }
        vk.vkUpdateDescriptorSets(d.device, p.nbind, host.addr_of(&writes), 0, 0)
        p.set = set
        p.frame_no = d.frame_no
    }
    var dynoff: [u32; 16] = [0; 16]
    var nd: u32 = 0
    for i in 0..p.nbind {
        if p.bkinds[i as usize] == K_UNIFORM {
            dynoff[nd as usize] = p.offs[i as usize]
            nd += 1
        }
    }
    let cmd = d.frames[d.cur].cmd
    vk.vkCmdBindDescriptorSets(cmd, point, p.layout, 0, 1, host.addr_of(&p.set), nd, host.addr_of(&dynoff))
    if p.push > 0 {
        vk.vkCmdPushConstants(cmd, p.layout, vk.VK_SHADER_STAGE_ALL, 0, p.push, host.addr_of(&p.push_data))
    }
}

// ---- recording -------------------------------------------------------------------------

// Starts recording the current frame, when it is not yet.
pub fn begin(d: &mut Device) {
    if d.recording {
        return
    }
    let k = d.cur
    // what a flush submitted in this frame's last use has finished (its fence)
    reclaim(d, k)
    let f = &mut d.frames[k]
    check(vk.vkResetDescriptorPool(d.device, f.pool, 0))
    f.uoff = 0
    f.nq = 0
    check(vk.vkResetCommandBuffer(f.cmd, 0))
    let binfo = vk.VkCommandBufferBeginInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        pNext: 0,
        flags: vk.VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        pInheritanceInfo: 0,
    }
    check(vk.vkBeginCommandBuffer(f.cmd, &binfo))
    d.recording = true
    d.frame_no += 1
    if d.ts_ok {
        vk.vkCmdResetQueryPool(f.cmd, d.qpool, k as u32 * QUERIES, QUERIES)
    }
    timestamp(d, 0)
}

// A timestamp after what is recorded so far, marked with what it ends
// (0: the frame's start; else 1 + the stage's index, docs/gpu.md §7).
fn timestamp(d: &mut Device, mark: u8) {
    if !d.ts_ok {
        return
    }
    let k = d.cur
    let f = &mut d.frames[k]
    if f.nq >= QUERIES {
        return
    }
    vk.vkCmdWriteTimestamp(f.cmd, vk.VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, d.qpool, k as u32 * QUERIES + f.nq)
    f.marks[f.nq as usize] = mark
    f.nq += 1
}

// Every shader write before this is seen by every shader read and write
// after it (docs/gpu.md §5.5: the storage buffers of one frame, and of a
// frame and the next on the one queue).
fn barrier(d: &Device) {
    let mb = vk.VkMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_SHADER_WRITE_BIT | vk.VK_ACCESS_SHADER_READ_BIT,
        dstAccessMask: vk.VK_ACCESS_SHADER_WRITE_BIT | vk.VK_ACCESS_SHADER_READ_BIT,
    }
    let stages = vk.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | vk.VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | vk.VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
    vk.vkCmdPipelineBarrier(d.frames[d.cur].cmd, stages, stages, 0, 1, host.addr_of(&mb), 0, 0, 0, 0)
}

pub fn dispatch(d: &mut Device, p: &mut Prog, stage: u32, gx: u32, gy: u32, gz: u32) {
    begin(d)
    if d.in_pass {
        // a render pass is open: end it (what it drew is kept: the pass
        // stores) and dispatch after it; a later draw opens another
        end_pass(d)
    }
    barrier(d)
    let cmd = d.frames[d.cur].cmd
    vk.vkCmdBindPipeline(cmd, vk.VK_PIPELINE_BIND_POINT_COMPUTE, p.pipes[stage as usize])
    bind_set(d, p, vk.VK_PIPELINE_BIND_POINT_COMPUTE)
    vk.vkCmdDispatch(cmd, gx, gy, gz)
    d.wrote = true
    timestamp(d, p.mark + stage as u8)
}

pub fn draw(d: &mut Device, p: &mut Prog, vs: u32, fs: u32, instances: u32, vertices: u32, topology: u32, blend: u32, depth: u32) {
    begin(d)
    if !d.in_pass {
        if d.wrote {
            barrier(d)
            d.wrote = false
        }
        if !begin_pass(d) {
            return
        }
    }
    let fmt = if d.tgt != 0 { d.tgt_fmt } else { d.format }
    let pipe = gpipe(d, p, vs, fs, topology, blend, depth, fmt)
    d.pass_mark = p.mark + vs as u8
    let cmd = d.frames[d.cur].cmd
    vk.vkCmdBindPipeline(cmd, vk.VK_PIPELINE_BIND_POINT_GRAPHICS, pipe)
    bind_set(d, p, vk.VK_PIPELINE_BIND_POINT_GRAPHICS)
    vk.vkCmdDraw(cmd, vertices, instances, 0, 0)
}

// Begins the render pass into the target: the texture of `target`
// (docs/gpu.md §10.8), or the next swapchain image (acquired once a frame).
// The first pass into a target in a frame clears it black and its depth to
// 1; a later one (after a dispatch, a submit()) loads them. False when the
// swapchain is out of date (a resize): it is made again and the frame
// draws nothing. With neither a target nor a window the draw has nowhere
// to go: the program ends, saying so.
fn begin_pass(d: &mut Device) -> bool {
    var fb: u64 = 0
    var w: u32 = 0
    var h: u32 = 0
    var pass: u64 = 0
    if d.tgt != 0 {
        let clear = d.tgt_frame != d.frame_no
        d.tgt_frame = d.frame_no
        fb = target_fb(d)
        w = d.tgt_w
        h = d.tgt_h
        let fmt = d.tgt_fmt
        pass = match pass_for(d, fmt, !clear, !clear, false) {
            Ok(x) => x,
            Err(_) => {
                fail(-3)
                0
            }
        }
    } else {
        if d.swapchain == 0 {
            var e = stdio.stderr()
            let _ = stdio.write(&mut e, "mote: gpu.vulkan: a draw with nowhere to draw: the device has no window (open_compute) and no target (gpu.target)\n")
            fail(-7)
            return false
        }
        if !d.acquired {
            var img: u32 = 0
            let r = vk.vkAcquireNextImageKHR(d.device, d.swapchain, 0xFFFF_FFFF_FFFF_FFFF, d.frames[d.cur].acquire, 0, &mut img)
            if r == vk.VK_ERROR_OUT_OF_DATE_KHR {
                return false
            }
            check(r)
            d.image = img
            d.acquired = true
            d.acq_waited = false
            d.win_cleared = false
        }
        let clear = !d.win_cleared
        d.win_cleared = true
        fb = d.fbs[d.image as usize]
        w = d.width
        h = d.height
        let fmt = d.format
        pass = match pass_for(d, fmt, !clear, !clear, true) {
            Ok(x) => x,
            Err(_) => {
                fail(-3)
                0
            }
        }
    }
    // the colour black, the depth 1 (a VkClearDepthStencilValue's depth
    // in the union's first four bytes)
    let clears: [vk.VkClearValue; 2] = [vk.VkClearValue { color: [0.0, 0.0, 0.0, 1.0] }, vk.VkClearValue { color: [1.0, 0.0, 0.0, 0.0] }]
    let binfo = vk.VkRenderPassBeginInfo {
        sType: vk.VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        pNext: 0,
        renderPass: pass,
        framebuffer: fb,
        renderArea: vk.VkRect2D { offset: vk.VkOffset2D { x: 0, y: 0 }, extent: vk.VkExtent2D { width: w, height: h } },
        clearValueCount: 2,
        pClearValues: host.addr_of(&clears),
    }
    let cmd = d.frames[d.cur].cmd
    vk.vkCmdBeginRenderPass(cmd, &binfo, vk.VK_SUBPASS_CONTENTS_INLINE)
    // clip space has +y up on every engine, as Metal's (docs/gpu.md §5.4):
    // Vulkan's points down, so the viewport is flipped (a negative height,
    // core since Vulkan 1.1)
    let hf = h as f32
    let vp = vk.VkViewport { x: 0.0, y: hf, width: w as f32, height: -hf, minDepth: 0.0, maxDepth: 1.0 }
    vk.vkCmdSetViewport(cmd, 0, 1, host.addr_of(&vp))
    let sc = vk.VkRect2D { offset: vk.VkOffset2D { x: 0, y: 0 }, extent: vk.VkExtent2D { width: w, height: h } }
    vk.vkCmdSetScissor(cmd, 0, 1, host.addr_of(&sc))
    d.in_pass = true
    true
}

// The target's framebuffer: made at its first pass (with a depth image of
// its size) and kept; eight at most, the oldest destroyed (after the queue
// is idle) for a ninth.
fn target_fb(d: &mut Device) -> u64 {
    for i in 0..d.ntfbs {
        if d.tfbs[i as usize].image == d.tgt {
            return d.tfbs[i as usize].fb
        }
    }
    if d.ntfbs as usize >= 8 {
        let _ = vk.vkDeviceWaitIdle(d.device)
        let o = d.tfbs[0]
        vk.vkDestroyFramebuffer(d.device, o.fb, 0)
        free_img(d.device, o.depth)
        for i in 1..8 {
            d.tfbs[i - 1] = d.tfbs[i]
        }
        d.ntfbs = 7
    }
    let w = d.tgt_w
    let h = d.tgt_h
    let fmt = d.tgt_fmt
    let depth = match depth_img(d, w, h) {
        Ok(x) => x,
        Err(_) => {
            fail(-2)
            no_img()
        }
    }
    let pass = match pass_for(d, fmt, false, false, false) {
        Ok(x) => x,
        Err(_) => {
            fail(-3)
            0
        }
    }
    let att: [u64; 2] = [d.tgt_view, depth.view]
    let finfo = vk.VkFramebufferCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        pNext: 0,
        flags: 0,
        renderPass: pass,
        attachmentCount: 2,
        pAttachments: host.addr_of(&att),
        width: w,
        height: h,
        layers: 1,
    }
    var fb: u64 = 0
    check(vk.vkCreateFramebuffer(d.device, &finfo, 0, &mut fb))
    d.tfbs[d.ntfbs as usize] = Tfb { image: d.tgt, fb: fb, depth: depth }
    d.ntfbs += 1
    fb
}

// Draws render into t from here on (std.gpu's target, docs/gpu.md §10.8);
// a u32 texture is refused (a fragment stage writes a float colour). The
// render pass open ends.
pub fn target(d: &mut Device, t: &Tex) -> bool {
    if t.format == vk.VK_FORMAT_R32_UINT {
        return false
    }
    if d.in_pass {
        end_pass(d)
    }
    d.tgt = t.image
    d.tgt_view = t.view
    d.tgt_fmt = t.format
    d.tgt_w = t.width
    d.tgt_h = t.height
    d.tgt_frame = 0
    true
}

pub fn target_window(d: &mut Device) {
    if d.in_pass {
        end_pass(d)
    }
    d.tgt = 0
}

fn end_pass(d: &mut Device) {
    vk.vkCmdEndRenderPass(d.frames[d.cur].cmd)
    d.in_pass = false
    let m = d.pass_mark
    timestamp(d, m)
    d.pass_mark = 0xFF
}

// Ends the frame's recording and submits it, signalling its fence (and,
// with an acquired image, waiting for it and signalling the image's done
// semaphore). False when nothing was recorded.
fn end_submit(d: &mut Device, present: bool) -> bool {
    if !d.recording {
        return false
    }
    if present && d.surface != 0 && !d.acquired {
        // a frame that drew nothing into the window still presents: a
        // cleared image
        if d.in_pass {
            end_pass(d)
        }
        let t = d.tgt
        d.tgt = 0
        if begin_pass(d) {
            end_pass(d)
        }
        d.tgt = t
    }
    if d.in_pass {
        end_pass(d)
    }
    if d.cap_want && d.acquired {
        copy_out(d)
    }
    let k = d.cur
    let cmd = d.frames[k].cmd
    check(vk.vkEndCommandBuffer(cmd))
    let fence = d.frames[k].fence
    check(vk.vkResetFences(d.device, 1, host.addr_of(&fence)))
    let wait_stage: u32 = vk.VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
    let acq = d.frames[k].acquire
    let done = d.done[d.image as usize]
    let info = vk.VkSubmitInfo {
        sType: vk.VK_STRUCTURE_TYPE_SUBMIT_INFO,
        pNext: 0,
        waitSemaphoreCount: if d.acquired && !d.acq_waited { 1 } else { 0 },
        pWaitSemaphores: host.addr_of(&acq),
        pWaitDstStageMask: host.addr_of(&wait_stage),
        commandBufferCount: 1,
        pCommandBuffers: host.addr_of(&cmd),
        signalSemaphoreCount: if d.acquired && present { 1 } else { 0 },
        pSignalSemaphores: host.addr_of(&done),
    }
    check(vk.vkQueueSubmit(d.queue, 1, host.addr_of(&info), fence))
    d.acq_waited = d.acquired
    d.frames[k].submitted = true
    d.recording = false
    true
}

// The commands recorded so far submitted now, not waited for (std.gpu's
// flush, the handle's submit()): the frame goes on in another command
// buffer of the frame's, and its fence, signalled after everything
// submitted before it on the queue, covers both (docs/gpu.md §10.8).
pub fn flush(d: &mut Device) {
    if !d.recording {
        return
    }
    if d.in_pass {
        end_pass(d)
    }
    let k = d.cur
    if d.frames[k].nused as usize >= 8 {
        // more than eight a frame: the queue drains, the buffers return
        check(vk.vkQueueWaitIdle(d.queue))
        reclaim(d, k)
    }
    let cmd = d.frames[k].cmd
    check(vk.vkEndCommandBuffer(cmd))
    let wait_stage: u32 = vk.VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
    let acq = d.frames[k].acquire
    let info = vk.VkSubmitInfo {
        sType: vk.VK_STRUCTURE_TYPE_SUBMIT_INFO,
        pNext: 0,
        waitSemaphoreCount: if d.acquired && !d.acq_waited { 1 } else { 0 },
        pWaitSemaphores: host.addr_of(&acq),
        pWaitDstStageMask: host.addr_of(&wait_stage),
        commandBufferCount: 1,
        pCommandBuffers: host.addr_of(&cmd),
        signalSemaphoreCount: 0,
        pSignalSemaphores: 0,
    }
    check(vk.vkQueueSubmit(d.queue, 1, host.addr_of(&info), 0))
    d.acq_waited = d.acquired
    let f = &mut d.frames[k]
    f.used[f.nused as usize] = cmd
    f.nused += 1
    var next: u64 = 0
    if f.nspare > 0 {
        f.nspare -= 1
        next = f.spare[f.nspare as usize]
    } else {
        let ainfo = vk.VkCommandBufferAllocateInfo {
            sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            pNext: 0,
            commandPool: d.cmdpool,
            level: vk.VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            commandBufferCount: 1,
        }
        check(vk.vkAllocateCommandBuffers(d.device, &ainfo, host.addr_of(&next)))
    }
    check(vk.vkResetCommandBuffer(next, 0))
    let binfo = vk.VkCommandBufferBeginInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        pNext: 0,
        flags: vk.VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        pInheritanceInfo: 0,
    }
    check(vk.vkBeginCommandBuffer(next, &binfo))
    d.frames[k].cmd = next
}

// The command buffers a flush submitted in frame k, once they finished:
// ready to record into again.
fn reclaim(d: &mut Device, k: usize) {
    let f = &mut d.frames[k]
    for i in 0..f.nused {
        if f.nspare < 8 {
            f.spare[f.nspare as usize] = f.used[i as usize]
            f.nspare += 1
        }
    }
    f.nused = 0
}

// The texels into dst, rows from the top, on the spot: a copy into a
// staging buffer after every command submitted before (which a texture
// written by a pass or a dispatch needs), the queue waited for.
pub fn texture_read(d: &mut Device, t: &Tex, dst: usize, n: u64) {
    let stage = match buffer(d, n, 0) {
        Ok(b) => b,
        Err(_) => {
            fail(-2)
            return
        }
    }
    let cmd = once_begin(d)
    let range = vk.VkImageSubresourceRange { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 }
    let before = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_MEMORY_WRITE_BIT,
        dstAccessMask: vk.VK_ACCESS_TRANSFER_READ_BIT,
        oldLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        newLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: t.image,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&before))
    let region = vk.VkBufferImageCopy {
        bufferOffset: 0,
        bufferRowLength: 0,
        bufferImageHeight: 0,
        imageSubresource: vk.VkImageSubresourceLayers { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, mipLevel: 0, baseArrayLayer: 0, layerCount: 1 },
        imageOffset: vk.VkOffset3D { x: 0, y: 0, z: 0 },
        imageExtent: vk.VkExtent3D { width: t.width, height: t.height, depth: 1 },
    }
    vk.vkCmdCopyImageToBuffer(cmd, t.image, vk.VK_IMAGE_LAYOUT_GENERAL, stage.buffer, 1, host.addr_of(&region))
    once_end(d, cmd)
    read(&stage, 0, dst, n)
    buffer_free_on(d.device, stage)
}

// A command buffer for work done on the spot (a texture's copy in or out,
// its first layout), begun.
fn once_begin(d: &Device) -> u64 {
    let ainfo = vk.VkCommandBufferAllocateInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        pNext: 0,
        commandPool: d.cmdpool,
        level: vk.VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        commandBufferCount: 1,
    }
    var cmd: u64 = 0
    check(vk.vkAllocateCommandBuffers(d.device, &ainfo, host.addr_of(&cmd)))
    let binfo = vk.VkCommandBufferBeginInfo {
        sType: vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        pNext: 0,
        flags: vk.VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        pInheritanceInfo: 0,
    }
    check(vk.vkBeginCommandBuffer(cmd, &binfo))
    cmd
}

// Ends it, submits it, waits for the queue and frees it.
fn once_end(d: &Device, cmd: u64) {
    check(vk.vkEndCommandBuffer(cmd))
    let info = vk.VkSubmitInfo {
        sType: vk.VK_STRUCTURE_TYPE_SUBMIT_INFO,
        pNext: 0,
        waitSemaphoreCount: 0,
        pWaitSemaphores: 0,
        pWaitDstStageMask: 0,
        commandBufferCount: 1,
        pCommandBuffers: host.addr_of(&cmd),
        signalSemaphoreCount: 0,
        pSignalSemaphores: 0,
    }
    check(vk.vkQueueSubmit(d.queue, 1, host.addr_of(&info), 0))
    check(vk.vkQueueWaitIdle(d.queue))
    vk.vkFreeCommandBuffers(d.device, d.cmdpool, 1, host.addr_of(&cmd))
}

// Presents the frame: submits it, presents its image, and moves on to the
// next frame, whose fence (submitted FRAMES - 1 presents ago) the caller
// awaits through `frame_fence` before recording into it.
pub fn present_begin(d: &mut Device) {
    if !end_submit(d, true) {
        begin(d)
        let _ = end_submit(d, true)
    }
    if d.acquired {
        let done = d.done[d.image as usize]
        let sc = d.swapchain
        let img = d.image
        let pinfo = vk.VkPresentInfoKHR {
            sType: vk.VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            pNext: 0,
            waitSemaphoreCount: 1,
            pWaitSemaphores: host.addr_of(&done),
            swapchainCount: 1,
            pSwapchains: host.addr_of(&sc),
            pImageIndices: host.addr_of(&img),
            pResults: 0,
        }
        let r = vk.vkQueuePresentKHR(d.queue, &pinfo)
        d.acquired = false
        if r == vk.VK_ERROR_OUT_OF_DATE_KHR || r == vk.VK_SUBOPTIMAL_KHR {
            let _ = vk.vkDeviceWaitIdle(d.device)
            let w = d.width
            let h = d.height
            let _ = swapchain(d, w, h)
        } else {
            check(r)
        }
    }
    d.cur = (d.cur + 1) % FRAMES
}

// Submits what is recorded (no present): its fence is `frame_fence` until
// the next submit or present.
pub fn submit_begin(d: &mut Device) -> bool {
    let k = d.cur
    if !end_submit(d, false) {
        return false
    }
    // the same frame is recorded again next, after its fence
    d.cur = k
    true
}

// The fence the caller awaits before the current frame may be recorded
// again; 0 when it was never submitted.
pub fn frame_fence(d: &Device) -> u64 {
    if d.frames[d.cur].submitted { d.frames[d.cur].fence } else { 0 }
}

pub fn device_handle(d: &Device) -> u64 { d.device }

// Waits on the spot for fence (the wait thread's call, docs/gpu.md §5.5).
pub fn wait_fence(device: u64, fence: u64) -> i32 {
    var f = fence
    vk.vkWaitForFences(device, 1, host.addr_of(&f), vk.VK_TRUE, 0xFFFF_FFFF_FFFF_FFFF)
}

// After the current frame's fence: its timestamps read back into the
// profile (docs/gpu.md §7).
pub fn frame_done(d: &mut Device) {
    let k = d.cur
    if !d.frames[k].submitted {
        return
    }
    d.frames[k].submitted = false
    if d.cap_done && k == d.cap_frame {
        d.cap_done = false
        d.cap_ready = true
    }
    if !d.ts_ok || d.frames[k].nq == 0 {
        return
    }
    let n = d.frames[k].nq
    var raw: [u64; 64] = [0; 64]
    let r = vk.vkGetQueryPoolResults(d.device, d.qpool, k as u32 * QUERIES, n, 8 * n as usize, host.addr_of(&raw), 8, vk.VK_QUERY_RESULT_64_BIT)
    if r != vk.VK_SUCCESS {
        return
    }
    let period = d.ts_period
    for i in 0..n {
        let t = i as usize
        d.last_ns[t] = ((raw[t] - raw[0]) as f32 * period) as u64
        d.last_marks[t] = d.frames[k].marks[t]
    }
    d.last_n = n
}

// The last finished frame's profile: n timestamps, in ns from its start,
// each after what its mark says.
pub fn last_profile(d: &Device, ns: &mut [u64; 64], marks: &mut [u8; 64]) -> u32 {
    for i in 0..d.last_n {
        ns[i as usize] = d.last_ns[i as usize]
        marks[i as usize] = d.last_marks[i as usize]
    }
    d.last_n
}

pub fn size(d: &Device) -> (u32, u32) { (d.width, d.height) }

// The frames recorded so far.
pub fn frame_number(d: &Device) -> u64 { d.frame_no }

pub fn close(d: Device) {
    var d = d
    let _ = vk.vkDeviceWaitIdle(d.device)
    drop_images(&mut d)
    for k in 0..FRAMES {
        let f = &d.frames[k]
        vk.vkDestroyFence(d.device, f.fence, 0)
        vk.vkDestroySemaphore(d.device, f.acquire, 0)
        vk.vkDestroyDescriptorPool(d.device, f.pool, 0)
        vk.vkUnmapMemory(d.device, f.umem)
        vk.vkDestroyBuffer(d.device, f.ubuf, 0)
        vk.vkFreeMemory(d.device, f.umem, 0)
    }
    if d.qpool != 0 {
        vk.vkDestroyQueryPool(d.device, d.qpool, 0)
    }
    vk.vkDestroyCommandPool(d.device, d.cmdpool, 0)
    if d.swapchain != 0 {
        vk.vkDestroySwapchainKHR(d.device, d.swapchain, 0)
    }
    for i in 0..d.ntfbs {
        vk.vkDestroyFramebuffer(d.device, d.tfbs[i as usize].fb, 0)
        free_img(d.device, d.tfbs[i as usize].depth)
    }
    free_img(d.device, d.wdepth)
    for i in 0..d.npasses {
        vk.vkDestroyRenderPass(d.device, d.passes[i as usize], 0)
    }
    vk.vkDestroyDevice(d.device, 0)
    if d.surface != 0 {
        vk.vkDestroySurfaceKHR(d.instance, d.surface, 0)
    }
    vk.vkDestroyInstance(d.instance, 0)
    d.leak()
}

// ---- capture (docs/gpu.md §5.7) --------------------------------------------------------

// The next presented frame is copied into host memory as it is presented:
// width x height pixels of 4 bytes in the swapchain's format (B, G, R, A
// for B8G8R8A8). False when the swapchain images cannot be copied from.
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

fn copy_out(d: &mut Device) {
    let cmd = d.frames[d.cur].cmd
    let img = d.images[d.image as usize]
    let range = vk.VkImageSubresourceRange { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 }
    let to_src = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        dstAccessMask: vk.VK_ACCESS_TRANSFER_READ_BIT,
        oldLayout: vk.VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        newLayout: vk.VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: img,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&to_src))
    let region = vk.VkBufferImageCopy {
        bufferOffset: 0,
        bufferRowLength: 0,
        bufferImageHeight: 0,
        imageSubresource: vk.VkImageSubresourceLayers { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, mipLevel: 0, baseArrayLayer: 0, layerCount: 1 },
        imageOffset: vk.VkOffset3D { x: 0, y: 0, z: 0 },
        imageExtent: vk.VkExtent3D { width: d.width, height: d.height, depth: 1 },
    }
    vk.vkCmdCopyImageToBuffer(cmd, img, vk.VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.cap.buffer, 1, host.addr_of(&region))
    let back = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_TRANSFER_READ_BIT,
        dstAccessMask: 0,
        oldLayout: vk.VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        newLayout: vk.VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: img,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, vk.VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&back))
    d.cap_want = false
    d.cap_done = true
    d.cap_frame = d.cur
}

// The captured frame's pixels once its fence has passed (after the
// present that copied it and the next): its address, or 0. The bytes are
// width x height x 4, rows from the top.
pub fn captured(d: &Device) -> usize {
    if d.cap_ready { d.cap.addr } else { 0 }
}

pub fn format(d: &Device) -> u32 { d.format }

// The timestamp mark of stage k of p (docs/gpu.md §7).
pub fn stage_mark(p: &Prog, k: u32) -> u8 { p.mark + k as u8 }

// ---- textures and samplers (docs/gpu.md §5.3) ---------------------------------------

// A 2D image with its memory and view, kept in the GENERAL layout (what a
// sampled and a storage binding both read, and a copy writes).
pub struct Tex {
    pub image: u64,
    pub memory: u64,
    pub view: u64,
    pub format: u32,
    pub width: u32,
    pub height: u32,
    pub texel: u32,      // bytes a texel
}

// A texture of width x height texels of the VkFormat format (texel its
// bytes), sampled and storage both, device-local where a memory type is.
pub fn texture(d: &Device, width: u32, height: u32, format: u32, texel: u32) -> Result<Tex, Error> {
    // sampled, storage, a render target (std.gpu's target), copied in and out
    let usage = vk.VK_IMAGE_USAGE_SAMPLED_BIT | vk.VK_IMAGE_USAGE_STORAGE_BIT | vk.VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        vk.VK_IMAGE_USAGE_TRANSFER_SRC_BIT | vk.VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
    let i = make_img(d, width, height, format, usage, vk.VK_IMAGE_ASPECT_COLOR_BIT)?
    // GENERAL from the start, the one layout a texture has (a compute stage
    // may write it before anything is copied in)
    let cmd = once_begin(d)
    let range = vk.VkImageSubresourceRange { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 }
    let to_general = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: 0,
        dstAccessMask: vk.VK_ACCESS_MEMORY_READ_BIT | vk.VK_ACCESS_MEMORY_WRITE_BIT,
        oldLayout: vk.VK_IMAGE_LAYOUT_UNDEFINED,
        newLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: i.image,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, vk.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&to_general))
    once_end(d, cmd)
    Ok(Tex { image: i.image, memory: i.memory, view: i.view, format: format, width: width, height: height, texel: texel })
}

// Copies n bytes at src (width x height texels, rows from the top) into
// the texture through a staging buffer, on the spot: the device waits for
// the copy before this returns.
pub fn texture_write(d: &mut Device, t: &Tex, src: usize, n: u64) {
    let stage = match buffer(d, n, 0) {
        Ok(b) => b,
        Err(_) => {
            fail(-2)
            return
        }
    }
    write(&stage, 0, src, n)
    let cmd = once_begin(d)
    let range = vk.VkImageSubresourceRange { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, baseMipLevel: 0, levelCount: 1, baseArrayLayer: 0, layerCount: 1 }
    let to_dst = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_MEMORY_READ_BIT | vk.VK_ACCESS_MEMORY_WRITE_BIT,
        dstAccessMask: vk.VK_ACCESS_TRANSFER_WRITE_BIT,
        oldLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        newLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: t.image,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&to_dst))
    let region = vk.VkBufferImageCopy {
        bufferOffset: 0,
        bufferRowLength: 0,
        bufferImageHeight: 0,
        imageSubresource: vk.VkImageSubresourceLayers { aspectMask: vk.VK_IMAGE_ASPECT_COLOR_BIT, mipLevel: 0, baseArrayLayer: 0, layerCount: 1 },
        imageOffset: vk.VkOffset3D { x: 0, y: 0, z: 0 },
        imageExtent: vk.VkExtent3D { width: t.width, height: t.height, depth: 1 },
    }
    vk.vkCmdCopyBufferToImage(cmd, stage.buffer, t.image, vk.VK_IMAGE_LAYOUT_GENERAL, 1, host.addr_of(&region))
    let after = vk.VkImageMemoryBarrier {
        sType: vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        pNext: 0,
        srcAccessMask: vk.VK_ACCESS_TRANSFER_WRITE_BIT,
        dstAccessMask: vk.VK_ACCESS_SHADER_READ_BIT | vk.VK_ACCESS_SHADER_WRITE_BIT,
        oldLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        newLayout: vk.VK_IMAGE_LAYOUT_GENERAL,
        srcQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex: vk.VK_QUEUE_FAMILY_IGNORED,
        image: t.image,
        subresourceRange: range,
    }
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, vk.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, host.addr_of(&after))
    once_end(d, cmd)
    buffer_free_on(d.device, stage)
}

pub fn texture_free_on(device: u64, t: Tex) {
    let _ = vk.vkDeviceWaitIdle(device)
    vk.vkDestroyImageView(device, t.view, 0)
    vk.vkDestroyImage(device, t.image, 0)
    vk.vkFreeMemory(device, t.memory, 0)
}

// A sampler: linear (or nearest) filtering, coordinates clamped to the edge.
pub fn sampler(d: &Device, linear: bool) -> Result<u64, Error> {
    let f = if linear { vk.VK_FILTER_LINEAR } else { vk.VK_FILTER_NEAREST }
    let info = vk.VkSamplerCreateInfo {
        sType: vk.VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        pNext: 0,
        flags: 0,
        magFilter: f,
        minFilter: f,
        mipmapMode: vk.VK_SAMPLER_MIPMAP_MODE_NEAREST,
        addressModeU: vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        addressModeV: vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        addressModeW: vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        mipLodBias: 0.0,
        anisotropyEnable: vk.VK_FALSE,
        maxAnisotropy: 1.0,
        compareEnable: vk.VK_FALSE,
        compareOp: vk.VK_COMPARE_OP_ALWAYS,
        minLod: 0.0,
        maxLod: 0.0,
        borderColor: vk.VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
        unnormalizedCoordinates: vk.VK_FALSE,
    }
    var smp: u64 = 0
    if vk.vkCreateSampler(d.device, &info, 0, &mut smp) != vk.VK_SUCCESS {
        return Err(Error.NoMemory)
    }
    Ok(smp)
}

pub fn sampler_free_on(device: u64, smp: u64) {
    let _ = vk.vkDeviceWaitIdle(device)
    vk.vkDestroySampler(device, smp, 0)
}
