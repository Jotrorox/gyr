# std.gpu, the Vulkan engine and the SPIR-V emitter

Phase 4, task 91. The spec of `std/gpu/` (the device, its buffers, the
frame, and the Vulkan backend `gpu.vulkan` over the binding `gpu.vk`),
of the shader construct's Vulkan engine `std/hal/engines/spirv/` (the
SPIR-V module writer, its disassembler, the lowering of the lane AST and
the handle's runtime), of `mote prof --gpu` (`src/prof_gpu.c`), and of
the particle gate (`test/hw/gpu/`). The shader construct itself, its
header lines and the lane AST are docs/shader.md's (tasks 89, 90); the
CPU-lanes engine is there too. The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

doc.pdf, "GPU shaders": "A GPU is the same idea as a PIO block, scaled up
… the engine (Vulkan, Metal, later D3D12 and WebGPU) chosen from the host
manifest, never by the developer. There is no GLSL, HLSL or WGSL to learn
and no shader files beside the source." The plan (task 91): the lane AST
to SPIR-V binary at comptime, validated by a committed spirv-val output;
std.gpu over Vulkan 1.2 through task 83's dynamic imports; buffers and
textures as affine handles; descriptor sets and push constants assigned
by the compiler from the shader's bindings; a compute and a graphics
pipeline per Shader; a swapchain from an SDL3 surface (SDL3 bound
through bindgen, present only in the example); fences as executor
futures through a wait thread; the particle demo at 60 fps on the Mac
through MoltenVK, measured by `mote prof --gpu` reading timestamp
queries, its frame log committed.

**Decisions** (made without the plan's authors; each is a section below):

- *One SPIR-V module per stage* (§3.3), not one module with every entry
  point: a storage binding a compute stage writes is `NonWritable` in the
  vertex stage that reads it, which Vulkan requires of a vertex stage
  without `vertexPipelineStoresAndAtomics`, and a decoration belongs to a
  variable, not to an entry point.
- *SPIR-V 1.3* (§3.1): what Vulkan 1.1 consumes, so every Vulkan 1.2
  driver and MoltenVK take it; an entry point lists only its Input and
  Output variables.
- *Clip space has +y up* (§5.4), on every engine, as Metal's: the Vulkan
  backend flips its viewport (a negative height, core since 1.1).
- *Every buffer is host-visible and coherent memory* (§5.3), mapped for
  its life: one kind of memory, a `set` is a store, a `get` a load, and on
  Apple silicon (unified memory) and a resizable BAR it is device-local
  too. A staging path for discrete GPUs without one is not done.
- *The fence wait thread on macOS only* (§5.5). On Linux a program that
  imports is refused a `#[thread]` fn (docs/host.md §19.1: glibc's
  thread control block and Mote's thread block want the same register),
  and the file descriptor Vulkan could give the wake source
  (`VK_KHR_external_fence_fd`) is reached only through a function pointer,
  which Mote does not call; so Linux waits on the spot.
- *libvulkan by name in mote.toml* (§5.1): the program names `vulkan` in
  `[c] shared`, which the host manifest's `LIBS` resolves (Homebrew's
  loader on macOS, `libvulkan.so.1` on Linux).
- *A Vulkan handle is a `u64`* in `gpu.vk` (§5.2), and a pointer in a
  struct a `usize`: Mote makes no raw pointer from an integer, and a
  handle that crosses std.gpu's API is a number.

## 1. Files

| file | what |
|---|---|
| `std/gpu/gpu.mt` | the API: `open`, `open_compute`, `Buffer<T>`, `present`, `submit`, `finish`, `capture`, the `Surface` trait, the profile lines |
| `std/gpu/wait.macos.mt`, `wait.linux.mt` | a frame's fence as a future (§5.5) |
| `std/gpu/vulkan/vulkan.mt` | the backend: the device, frames, buffers, the swapchain, shaders and pipelines, binding, recording, presenting, timestamps, capture |
| `std/gpu/vk/vk.mt` | the part of `vulkan_core.h` the backend calls (§5.2) |
| `std/hal/engines/spirv/spirv.mt` | the SPIR-V module writer (§3) |
| `std/hal/engines/spirv/dis.mt` | its disassembler, the engine's dump (§3.5) |
| `std/hal/engines/spirv/lower.mt` | the lane AST to SPIR-V (§4) |
| `std/hal/engines/spirv/hal.mt` | the handle's runtime over std.gpu (§4.4) |
| `src/prof_gpu.c` | `mote prof --gpu`'s report (§7) |
| `test/spirv/` | the writer's and the lowering's goldens, the spirv-val fixtures (§8) |
| `test/hw/gpu/` | the particle gate: the project, `run.sh`, the frame logs (§9) |

## 2. The host side

`hal.host` gained two built-ins for std.gpu (docs/host.md §9.1):
`size_of<T>()`, T's bytes in its layout, an immediate (what `Buffer<T>`
sizes its memory and copies a value by); and `prof_gpu()`, a constant:
whether `mote prof --gpu` built the image (§7). The host manifests'
`CAPS.gpu` is true on macos-aarch64 and both Linux hosts (and on
windows-x86_64, whose image task 92 writes). macos-aarch64's `LIBS` maps
`vulkan` and `SDL3` to Homebrew's files on Apple silicon,
`/opt/homebrew/lib/libvulkan.1.dylib` and `/opt/homebrew/lib/libSDL3.0.dylib`;
the Linux hosts already mapped them to `libvulkan.so.1` and
`libSDL3.so.0`.

## 3. The SPIR-V writer (`std/hal/engines/spirv/spirv.mt`)

Everything is `#[comptime]`: the interpreter builds the words, the IR
never sees the writer. A `Module` keeps the sections of the
specification's logical layout (§2.4) apart, each a capped array of
words that its functions append to, and `words(&m)` puts them together
behind the header:

| section | written by |
|---|---|
| capabilities | `capability` (each once; `new` asks for `Shader`, `t_mat` for `Matrix`, a 64-bit or 16-bit type for its own) |
| extensions and imports | `glsl` (the `GLSL.std.450` import, made the first time an `ext` wants it) |
| the memory model | `new`: `Logical GLSL450` |
| entry points | `entry_point(model, fn, name, interface)` |
| execution modes | `exec_mode` (`LocalSize`, `OriginUpperLeft`) |
| debug names | `name`, `member_name` |
| annotations | `decorate`, `member_decorate` |
| types, constants, globals | `t_*`, `c_*`, `global` |
| functions | `begin_fn`, `local`, `op`, `op_void`, `ext`, `label`, `end_fn` |

### 3.1 The header

Magic `0x07230203`, version 1.3 (`0x00010300`), generator 0 (no
registered tool), the bound (the next id), schema 0.

### 3.2 Ids, types and constants

`id` hands out ids from 1 in the order they are asked for, so a module's
numbering is a function of the lowering's order, and the goldens fix it.
A type or constant is made once (`made`): its opcode, result type and
operands are its key, and a second request gives the first id. The
specification forbids two non-aggregate types of the same operands
(§2.8); a struct is never shared (`t_struct`: its decorations, `Block`
and the offsets, belong to it). `t_array(elem, n)` makes the constant n
itself, as the specification wants an id there. A float constant is
given by its bits (`c_f32(bits)`): the interpreter has no floats, and the
lowering makes the bits from the literal's text (§4.3).

### 3.3 Functions and blocks

`begin_fn` writes `OpFunction` and its first `OpLabel`; the function's
`OpVariable`s (`local`) are kept apart and put first in that block by
`end_fn`, as §2.4 requires, wherever in the body the lowering asks for
them. `op` writes an instruction with a result and gives its id; `op_void`
one without; `label` starts a block. Structured control flow is the
lowering's: an `if` is `OpSelectionMerge` then `OpBranchConditional`, a
loop `OpLoopMerge` in its header (§4.2).

### 3.4 Limits

A section holds `MAX_WORDS` (32 768) words; 1024 types and constants are
keyed. Each is an error at the shader naming the limit when a lowering
crosses it (the interpreter's capped-array overflow, docs/comptime.md).

### 3.5 The disassembler (`dis.mt`)

The engine's dump, as `mote check --shaders` prints it under the lane
AST: the module as `spirv-dis --raw-id` writes it (`%N = OpTypeInt 32
0`, the enumerants by name, strings quoted), for every opcode and operand
kind the lowering emits. `test/spirv/` compares it with spirv-dis's own
text of the same binary (§8), so the two disassemblies check each other.

## 4. The engine (`hal.engines.spirv`)

### 4.1 What the compiler gives it

The engine is called as docs/shader.md §11 says: `lower(h: &Header, l:
&Lanes) -> Image` after the lane parse, in the same evaluation; `dump(h,
l, img, out)` for `mote check --shaders`. Its `Image` (engine.mt) holds
`source`, Mote source the compiler compiles as a file of the shader's
module (docs/shader.md §13, as the CPU-lanes engine's), and the modules
themselves: `words`, every stage's module one after another, stage k's at
`first[k]` for `len[k]` words. `lower` lowers each stage (`lower_stage`,
lower.mt) and writes the source (§4.4).

A stage's module (lower.mt):

- **Bindings.** Only those the stage reads or writes (`Stage.reads |
  writes`), each a variable of its own: a uniform (`Uniform`), push
  (`PushConstant`) or storage (`StorageBuffer`) binding is a `Block`
  struct whose one member, at offset 0, is the binding's struct or its
  runtime array of elements (`ArrayStride` the element's std430 stride),
  `NonWritable` when the stage does not write it (a vertex stage reading a
  buffer a compute stage writes needs no `vertexPipelineStoresAndAtomics`);
  a texture an image (`Sampled` 1 for one `sample` reads, else a storage
  image of its format: `Rgba32f`, `Rgba8`, `R32f`, `R32ui`), a sampler a
  sampler, both `UniformConstant`. `DescriptorSet` and `Binding` are the
  binding's set and slot (push has none).
- **Types.** One SPIR-V type per lane type (`ty`, made the first time a
  stage needs it): a gpu struct with every member's `Offset` (the std430
  offsets of docs/shader.md §3.2) and a matrix member's `ColMajor` and
  `MatrixStride`, an array with its `ArrayStride`, `q<I,F>` refused
  (`q<I,F> lanes are the CPU-lanes engine's: engine 'spirv' has no fixed
  point`).
- **Inputs.** `id`, `local_id`, `workgroup_id`: `GlobalInvocationId`,
  `LocalInvocationId`, `WorkgroupId` (uvec3), their x loaded at the entry;
  a vertex stage's `id` and `v`: `InstanceIndex` and `VertexIndex`;
  `pixel`: `FragCoord`; a varying: an `Input` at its location (`Flat`
  unless f32). **Outputs**: a vertex stage's `Position` built-in and a
  variable per varying it writes (`Location` its index); a fragment
  stage's colour at location 0. The entry point (`main`) lists them;
  `LocalSize` is the compute stage's workgroup, `OriginUpperLeft` the
  fragment stage's mode.
- **Values.** A `let` is a value; a `var` (and a `for` counter) a
  `Function` variable, stored and loaded. A place (`ps[id]`, `p.vel`,
  `p.vel.x`, `bins[b].count`) is an `OpAccessChain` from its variable; a
  field, element or lane of a value an `OpCompositeExtract` (a constant
  index), `OpVectorExtractDynamic` (a vector at run time), or a store into
  a `Function` variable and an access chain (an array or matrix value
  indexed at run time: doc.pdf's `[simd(-1.0, -1.0), …][v]`). A swizzle of
  several lanes is `OpVectorShuffle`, a splat and a construction
  `OpCompositeConstruct`.

### 4.2 Structured control flow

- `if c { … } else { … }`: `OpSelectionMerge %merge None` and
  `OpBranchConditional`, each branch ending in a branch to the merge block
  unless it returned, broke or continued; when no path reaches the merge
  block it holds `OpUnreachable`, and the statements after the `if` are
  not lowered (none can run).
- `for i in a..b { … }`: the counter stored from a, b evaluated once,
  then a header block (`OpLoopMerge %merge %continue None`, a branch to the
  check), the check (`i < b`, signed or not, `OpBranchConditional` to the
  body or the merge block), the body, and the continue block (`i + 1`, a
  branch back to the header). `break` is a branch to the innermost loop's
  merge block, `continue` to its continue block.
- `match`: `OpSelectionMerge` and `OpSwitch` on the scrutinee (a `bool`
  as 0 or 1), each pattern's value a literal to its arm's block, `_` the
  default; each arm ends in a branch to the merge block.
- `return`: a vertex stage stores its `Position` (the clip position, then
  each varying in index order) and a fragment stage its colour, then
  `OpReturn`. A stage that ends without one returns there.
- `a && b`, `a || b`: one `OpLogicalAnd`/`Or` when b has no effect (no
  `atomic_add`, no texture write); else Mote's order, b only when it
  decides: a selection and an `OpPhi`.

### 4.3 Semantics a lane keeps on the GPU

docs/shader.md §7.1 gives a lane's arithmetic exactly, and the engine
emits what makes the GPU agree with the CPU-lanes engine:

- float `+ - * /`, `dot`, the matrix products and every GLSL.std.450
  instruction carry `NoContraction` (no fusing into fused multiply-add);
- integer `/` and `%`: 0 where the divisor is 0, and a signed quotient by
  -1 is the negation (wrapping) and its remainder 0, through `OpSelect`
  around a divisor made safe, where SPIR-V leaves both undefined;
- a shift's count is taken modulo 32 (`& 31`), as SPIR-V leaves a count
  past the width undefined;
- `x as i32` of an f32: `NClamp` to [-2^31, 2147483520], then
  `OpConvertFToS`, NaN 0 (`OpIsNan`, `OpSelect`); `as u32`: `NClamp` to
  [0, 4294967040] (a NaN clamps to 0), `OpConvertFToU`; `!=` of floats is
  `OpFUnordNotEqual` (true for a NaN), the other comparisons ordered;
- `min`, `max`, `clamp`, `abs` per type (`FMin`, `SMin`, `UMin`, …),
  `mix` with a scalar weight splatted, `sample` with an implicit level in
  a fragment stage and level 0 (`Lod`) elsewhere, `atomic_add` an
  `OpAtomicIAdd` at device scope, `barrier` an `OpControlBarrier` at
  workgroup scope with acquire-release on workgroup and uniform memory,
  `subgroup_sum` an `OpGroupNonUniformFAdd`/`IAdd` `Reduce` (capabilities
  `GroupNonUniform`, `GroupNonUniformArithmetic`).

Literals come as their bits (`Lit.bits`: an f32's IEEE bits), so the
engine needs no float arithmetic at compile time.

### 4.4 The handle at run time

`lower` writes, for shader S, Mote source over std.gpu (`use gpu as
S__gpu`, `use gpu.vulkan as S__vk`, `use hal.host as S__host`):

```
const S__SPV: [u32; N] = [0x07230203, …]          // the stages' modules
const S__STAGES: [S__vk.Stage; n] = [S__vk.Stage { kind: 1, first: 0, len: 501 }, …]
const S__KINDS: [u8; m] = [1, 2]                    // the descriptor set's bindings by slot
pub struct S__Lanes { dev: &mut S__gpu.Gpu, prog: S__vk.Prog }
fn S__load(dev: &mut S__gpu.Gpu) -> S__Lanes        // prog_load: modules, layouts, compute pipelines; the stages named for mote prof --gpu
fn S__bind_B(h: &mut S__Lanes, v: &T)               // uniform: copied into the frame's ring; push: kept for the next dispatch or draw
fn S__bind_B(h: &mut S__Lanes, v: &S__gpu.Buffer<E>) // storage; Texture, Sampler likewise
fn S__run_STAGE(h: &mut S__Lanes, groups: u32)      // dispatch
fn S__draw_V_F(h: &mut S__Lanes, instances: u32, vertices: u32, topology: u32, blend: bool, depth: bool)
fn S__submit(h: &mut S__Lanes)
async fn S__readback(h: &mut S__Lanes)               // std.gpu's submit: the frame submitted and its fence awaited
```

so that `particles.load(&mut dev)` keeps the device in the handle and
every method reaches it, as doc.pdf's loop writes them (no device
argument after `load`). A graphics pipeline is made at the first draw of
its (vertex, fragment, topology, blend) and kept (gpu.vulkan's `gpipe`);
the descriptor set is written into the frame's pool when a binding
changed or a new frame began.

## 5. std.gpu over Vulkan

### 5.1 The instance and the device

`gpu.open(&win)` (an async fn, as doc.pdf awaits it) creates the instance
with the window system's instance extensions (`Surface.vk_extensions`)
and, when the loader lists it, `VK_KHR_portability_enumeration` with its
flag (the loader shows MoltenVK, a portability driver, only to such an
instance), asks the window for its surface (`Surface.vk_surface`), and
opens the device (`gpu.vulkan.open`): the physical device with a queue
family that has graphics and compute and can present to the surface,
discrete before integrated before virtual before CPU (the plan's "the
queue the manifest prefers": every host prefers the most capable
device; a host manifest field is not needed until one prefers
otherwise), with `VK_KHR_swapchain` and, when the device lists it,
`VK_KHR_portability_subset` (MoltenVK's; a portability device must be
asked for it by name). `gpu.open_compute()` opens a device with no
surface, for compute and readback alone. Failures are a `gpu.Error`:
`NoLoader` (no driver), `NoDevice`, `NoMemory`, `Surface`, `Swapchain`,
`Pipeline`, `Vulkan(VkResult)`.

### 5.2 The binding (`gpu.vk`)

Made from `mote bindgen vulkan_core.h --abi aarch64` and cut to what the
backend calls (the subset's lists are its declarations), with the two
changes of the decisions above: every handle is a `u64`, a pointer in a
struct a `usize` (filled with `hal.host.addr_of`/`addr`). A parameter
that takes one value is `&T`/`&mut T`; one that takes an array (its name
ends in `s` in the header: `pSubmits`, `pFences`) or `void *` is a
`usize`. The numbers are the header's; `VkPhysicalDevicePortabilitySubsetFeaturesKHR`
is `vulkan_beta.h`'s; the union `VkClearValue` is its color member.

### 5.3 Buffers

`gpu.buffer<T>(&dev, n, Usage.Storage)` is n values of T in host-visible,
coherent memory (device-local too where a memory type is both), mapped
for its life; `set(i, &v)` and `get(i, &mut v)` copy one value through
the mapping (a bounds check first), `release()` frees it (the device
waits for its queue: a frame in flight may still read it). A Buffer is
affine and keeps the VkDevice it was made on, so `buf.release()` needs no
device, as doc.pdf writes it. A write is seen by the next frame recorded;
a read sees what the last frame waited for wrote.

### 5.4 Frames

Two frames in flight (`FRAMES`). Each has a command buffer, a fence, a
semaphore for its swapchain image, a descriptor pool reset when the frame
is recorded again, a 64 KB uniform ring and its timestamp queries. The
first command after a present starts recording the current frame. A
dispatch is preceded by a memory barrier (every shader write before it
visible to every shader access after it: the storage of one frame, and
of a frame and the next on the one queue); a draw after a dispatch
likewise, and opens the render pass on the swapchain image it acquires
(once a frame), cleared black, with the viewport flipped so that clip
space has +y up (the decisions); a dispatch after a draw ends the pass.
`present()` ends the frame (a frame that drew nothing still clears and
presents its image), submits it, presents it, moves to the other frame
and awaits that frame's fence (§5.5); an out-of-date or suboptimal
swapchain (a resize) is made again at the window's new size. `submit()`
submits without presenting and awaits the same frame's fence, after
which a buffer's `get` sees what the GPU wrote; `finish()` does the same
on the spot, for a program with no executor.

### 5.5 Fences as futures

On macOS the first wait starts std.gpu's wait thread (`fence_waiter`, a
`#[thread]` fn of `wait.macos.mt`, in one of std.thread's slots) and
makes a pipe whose read end is non-blocking; each wait puts a
`FenceWait { device, fence, fd }` in the thread's queue and awaits the
read end in the executor's wake source (`os.wake.ready`, kqueue); the
thread waits in `vkWaitForFences` and writes a byte. So a task waiting on
the GPU costs nothing while it waits, and the executor runs other tasks
meanwhile. `close` ends the thread (a zero fence) and joins it. When no
slot is free the wait is made on the spot. On Linux (`wait.linux.mt`,
the decisions) the wait is on the spot.

### 5.6 Errors in a frame

A Vulkan error while recording or submitting (a device lost) ends the
program (`fail`: an `unwrap` of an `Err`), since a frame loop cannot go on
from it.

### 5.7 Capture

`gpu.capture(&mut dev)` copies the next presented image into host memory
as it is presented (the swapchain is made with `TRANSFER_SRC` when the
surface allows it); `gpu.captured(&dev)` gives its bytes once the GPU has
finished that frame (after the second present), as a `&mapped [u8]` of
width × height × 4 in the swapchain's format (`gpu.format`). The gate
uses it to check what was drawn (§9).

## 6. A window: the `Surface` trait

std has no window toolkit (doc.pdf). Anything with the three methods is
a surface: `vk_extensions(&self) -> Names` (the window system's instance
extensions, an array of C strings and its length, as SDL3's
`SDL_Vulkan_GetInstanceExtensions` gives it), `vk_surface(&self,
instance: u64) -> u64` (the `VkSurfaceKHR` it makes, 0 when it cannot)
and `pixels(&self) -> Size`. The particle gate's `Window` is SDL3's,
through bindgen: `SDL_init.h`, `SDL_video.h` and `SDL_events.h` as the
module `c.sdl` (committed as `mote bindgen` wrote it), and `SDL_vulkan.h`'s
three functions declared by hand, since their Vulkan handles are raw
pointers Mote makes from no integer.

## 7. `mote prof --gpu`

    mote prof --gpu FILE.mt|DIR [--host NAME] [--until TIME] [-o LOG] [-- ARGS…]

doc.pdf: "mote prof --gpu reads the engine's timestamp queries and
attributes frame time to stages." `cmd_prof` (`src/driver.c`) builds the
program with `program.prof_gpu` set — `hal.host.prof_gpu()` is then
true — and without the sampler (`HOST_OPT_PROF` is the CPU profile's,
docs/prof.md; `--flame`, `--raw`, `--samples`, `--source`, `--event` and
`--rate` are refused with `--gpu`), runs it on this machine (the GPU is
this machine's: another host is refused), reads its stderr as the
sampler's lines are read (docs/prof.md §3: the lines that begin `mote:
prof ` are kept, the rest passed on), and `prof_gpu_report`
(`src/prof_gpu.c`) prints the report; `-o LOG` writes the frame log.

**What the image writes.** The Vulkan backend writes a timestamp
(`vkCmdWriteTimestamp`, bottom of pipe) at the start of each frame,
after each dispatch and at the end of each render pass, into the
frame's 64 queries, each with a *mark*: 0 the frame's start, else the
stage whose commands it ends — a shader loaded as the device's k-th
takes marks `1 + 8k` to `8 + 8k`, its stage s `1 + 8k + s`, and a render
pass's timestamp takes the mark of its last draw's vertex stage. When a
frame's fence has passed, the backend reads its queries
(`vkGetQueryPoolResults`, 64-bit), scales them by the device's
`timestampPeriod` into ns from the frame's start, and std.gpu writes one
line on stderr; a shader's load names its stages' marks:

    mote: prof gpu stage MARK NAME
    mote: prof gpu frame N cpu NS gpu K MARK:NS MARK:NS …

N is the frames recorded so far, NS the host's monotonic clock at the
line (one line a present: the line's clock is the frame's cadence), K
the frame's timestamps, written from the second (the first is 0). A
device without timestamps (`timestampComputeAndGraphics` false) writes
`gpu 0`.

**The report.** The frame rate is the lines' count less one over the
time from the first line's clock to the last's; the frame interval's
mean, median, 99th percentile and maximum and how many frames took more
than 1/60 s by over a millisecond; the GPU time a frame (its last
timestamp); and per mark, in mark order, the stage's time (its
timestamp less the one before it: the commands since the last
timestamp) with its share of all GPU time:

    gpu profile of test/hw/gpu/particles: 36011 frames in 600.03 s
    frame rate: 60.0 fps; frame interval mean 16.66 ms, p50 16.67, p99 17.40, max 33.37 (2 over 1/60 s by more than 1 ms)
    gpu time a frame: mean 0.512 ms, p50 0.481, p99 0.920, max 2.031
      stage                          mean ms       p50       p99       max  share
      particles.step                   0.090     0.083     0.180     0.540  17.6%
      particles.corner + shade         0.422     0.398     0.760     1.511  82.4%

**The frame log** (`-o`): two `#` lines (the run, the columns), then a
line per frame: N, its time from the first line in ms, the interval to
the line before, the GPU time, and `NAME=ms` per timestamp. The gate's
logs are these (§9). Fewer than two frame lines is an error naming
where they come from.

On MoltenVK a timestamp is taken where Metal can sample its counters,
at a command encoder's boundary (MoltenVK closes an encoder at each
dispatch and render pass), so the times are of whole encoders, which is
what a stage's dispatch and a pass's draws are here.

## 8. Tests

## 9. The particle gate (`test/hw/gpu/`)
