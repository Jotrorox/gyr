# std.gpu, the Vulkan and Metal engines, the SPIR-V and MSL emitters

Phase 4, tasks 91 and 93. The spec of `std/gpu/` (the device, its buffers, the
frame, the Vulkan backend `gpu.vulkan` over the binding `gpu.vk`, and the
Metal backend `gpu.metal` over the Objective-C runtime's binding
`gpu.objc`, §10), of the Metal engine `std/hal/engines/msl/` (§10.2),
of the shader construct's Vulkan engine `std/hal/engines/spirv/` (the
SPIR-V module writer, its disassembler, the lowering of the lane AST and
the handle's runtime), of `mote prof --gpu` (`src/prof_gpu.c`), and of
the particle gate (`test/hw/gpu/`), of std.gpu over the CPU-lanes engine
(`std/gpu/cpu/`, §11) and of the conformance tests (`test/gpu/`, §10.9).
The shader construct itself, its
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
- *std.gpu's backend loads its own libraries* (§10.1; task 93 revised
  task 91's "libvulkan by name in mote.toml"): the host manifest's `GPU`
  names, for each engine, the `LIBS` its backend's imports need, and an
  image that keeps one of std.gpu's imports loads those of the program's
  engine and no other's (`vulkan` for spirv; `objc`, `Metal`,
  `QuartzCore`, `Foundation` for msl). The program names in `[c] shared`
  only what it calls itself (SDL3). Task 91's refusal of an image without
  a Vulkan library (`test/spirv/err_noloader.mt`) is gone: there is no
  such image, and the engine, not the program, decides which library a
  build loads, so the same project builds for Metal or Vulkan unchanged.
- *Metal is macOS's default engine* (§10.1, docs/shader.md §11.1): every
  Mac has it, MoltenVK is a Homebrew package; Vulkan stays selectable on
  macOS by `[shader] engine = "spirv"` (or `--shader-engine spirv`), and
  both engines are tested on the Mac (§10.7).
- *A Vulkan handle is a `u64`* in `gpu.vk` (§5.2), and a pointer in a
  struct a `usize`: Mote makes no raw pointer from an integer, and a
  handle that crosses std.gpu's API is a number.
- *Metal as a complete backend* (the follow-up to task 93, §10.8–§10.9):
  every Lane Mote construct and handle operation runs on Metal, Vulkan and
  the CPU lanes, held to one another at run time by `test/gpu/` off the
  screen. That made these: textures as render targets (`gpu.target`) and
  read back (`gpu.read_texture`), so that a device with no window draws;
  depth (`depth = true`) on a D32 attachment every pass has; `submit()` a
  flush; `LineStrip`; a point list's points a pixel; a resized window's
  drawable size followed on Metal; std.gpu over the CPU-lanes engine
  (`gpu.cpu`, §11), so the same program runs on all three; the spirv
  engine writing out dot, the matrix products, length, normalize, cross,
  mix, min, max, clamp and abs in the CPU engine's order (§4.3), and
  MoltenVK told to compile without fast math; a uniform block's std430
  layout asked of the device (`uniformBufferStandardLayout`). What
  differs by the hardware's nature is written down, not hidden: an Apple
  GPU flushes f32 subnormals to zero, a subgroup is the device's width
  (§10.9).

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
| `std/gpu/metal/metal.mt` | the Metal backend: the same interface over Metal (§10.5) |
| `std/gpu/objc/objc.mt` | the part of the Objective-C runtime it calls, `objc_msgSend` by shape (§10.4) |
| `std/hal/engines/msl/lower.mt`, `engine.mt` | the Metal engine: the lane AST to MSL, the handle's runtime (§10.2, §10.3) |
| `test/msl/` | the MSL goldens and the fixture of the OS's compiler (§10.7) |
| `src/prof_gpu.c` | `mote prof --gpu`'s report (§7) |
| `test/spirv/` | the writer's and the lowering's goldens, the spirv-val fixtures (§8) |
| `test/hw/gpu/` | the particle gate: the project, `run.sh`, the frame logs (§9) |
| `std/gpu/cpu/cpu.mt` | std.gpu's backend for the CPU-lanes engine on a host: buffers and textures in the process's memory (§11) |
| `test/gpu/` | every engine at run time, off the screen: `lanes`, `draw`, `layer`, `compare.awk`, `run.sh`, `expected/` (§10.9) |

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
  `OpCompositeConstruct`; a swizzle of several lanes written (`v.yw = e`,
  `v.xz += e`) is a store a lane, each through an access chain, the value
  computed once (`lanes_store`).
- **The point size.** A vertex stage writes `PointSize` 1.0 too, so that a
  point list's points are a pixel on every driver (Vulkan leaves a point's
  size undefined when the stage does not write it).
- **Limits.** A push block is at most 128 bytes, the `maxPushConstantsSize`
  every device has (the engine lowers before the device is known):
  `engine 'spirv' takes a push block of at most 128 bytes (Vulkan's
  maxPushConstantsSize on every device); bind a larger struct as a
  uniform`, at the binding (`test/spirv/err_push_size.mt`). A uniform
  block is std430 (docs/shader.md §3.2), whose stride of 8 for a matrix
  or an array of vec2 a uniform block takes with Vulkan 1.2's
  `uniformBufferStandardLayout`: gpu.vulkan asks the device for it where
  the device has it, and `test/spirv/fixture.sh` validates with
  `--uniform-buffer-standard-layout` (`test/spirv/features.mt`'s matrix
  uniform found it).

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

- float `+ - * /` and every GLSL.std.450 instruction carry
  `NoContraction` (no fusing into fused multiply-add); `dot`, `length`,
  `normalize`, `cross`, `mix` and the matrix products are written out as
  the CPU-lanes engine computes them, each product and sum an instruction
  of its own in its order (left-to-right sums of products, `a + (b − a) ×
  t`, `a / sqrt(dot(a, a))`), as the Metal engine writes them (§10.2): a
  driver's `OpDot`, `OpMatrixTimesVector` or GLSL.std.450 `Length`,
  `Normalize`, `Cross`, `FMix` may compute in another order or precision
  (MoltenVK's are fused multiply-adds; `test/gpu/lanes` found `FMix` an
  ulp off);
- a float product is `OpFMul` with `NoContraction`, and where the exact
  product is zero the plain product's sign is taken (`OpFOrdEqual`,
  `OpSelect`): MoltenVK writes a `NoContraction` product as `fma(a, b,
  0)`, which gives +0 where the product is −0;
- gpu.vulkan tells MoltenVK to compile the MSL it makes with fast math
  off (`MVK_CONFIG_FAST_MATH_ENABLED` = 0, by `VK_EXT_layer_settings` at
  the instance's creation, where the loader offers it): its default
  compiles with fast math, which loses a division's last bit and a zero's
  sign (§5.1);
- integer `/` and `%`: 0 where the divisor is 0, and a signed quotient by
  -1 is the negation (wrapping) and its remainder 0, through `OpSelect`
  around a divisor made safe, where SPIR-V leaves both undefined;
- a shift's count is taken modulo 32 (`& 31`), as SPIR-V leaves a count
  past the width undefined;
- `x as i32` of an f32: `NClamp` to [-2^31, 2147483520], then
  `OpConvertFToS`, 2^31 and up 2147483647 (`OpFOrdGreaterThanEqual`,
  `OpSelect`: the clamp's bound converts to 2147483520, and Mote's `as`
  saturates to the maximum), NaN 0 (`OpIsNan`, `OpSelect`); `as u32`:
  `NClamp` to [0, 4294967040] (a NaN clamps to 0), `OpConvertFToU`, 2^32
  and up 4294967295. (Task 93 found the saturation missing: its integer
  check, §10.7, gave 2147483520 for +inf where the CPU gives the
  maximum.) `!=` of floats is
  `OpFUnordNotEqual` (true for a NaN), the other comparisons ordered;
- `min`, `max`, `clamp`, `abs` are the CPU engine's selects (`a < b ? a :
  b`, `x < 0 ? -x : x`, signed or unsigned compares for integers), not
  `FMin` and `FAbs`, whose NaN and −0 differ (`abs(-0.0)` is −0, as the CPU
  engine and the Metal engine give it), `mix` with a scalar weight
  splatted, `sample` with an implicit level in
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
fn S__submit(h: &mut S__Lanes)                       // std.gpu's flush: what is recorded starts on the GPU (§10.8)
async fn S__readback(h: &mut S__Lanes)               // std.gpu's submit: the frame submitted and its fence awaited
```

with the topologies `S__TOP_PointList`, `LineList`, `LineStrip`,
`TriangleList`, `TriangleStrip` as Vulkan numbers them (0 to 4).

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

**MoltenVK's portability subset.** MoltenVK is a portability driver:
the loader lists it only to an instance created with
`VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`, and the device must
enable `VK_KHR_portability_subset`; both are done when offered, and
nothing else differs. What the subset leaves out (triangle fans, point
polygons, events, separate stencil masks, …) is nothing std.gpu or a
lowered stage uses: every Lane Mote construct has a lowering MoltenVK
runs (the five test shaders' modules load on it, `test/hw/gpu`). What an
engine cannot lower is its compile-time error at the user's line naming
the engine, as with program: `q<I,F> lanes are the CPU-lanes engine's:
engine 'spirv' has no fixed point` (`test/spirv/err_fixed.mt`), and
docs/shader.md §11.2's.

**The backend interface.** std.gpu (`gpu.mt`, `wait.*.mt`) calls the
backend as `gpu.backend` (§10.1) and only through these functions, which
`gpu.vulkan`, `gpu.metal` and `gpu.cpu` (§11) all give with the same
signatures (and `ENGINE`, the backend's engine, `gpu.ENGINE_SPIRV`,
`gpu.ENGINE_MSL` or `gpu.ENGINE_CPU`);
each engine's generated source calls its own backend directly, and
`prog_load` is the engine's (SPIR-V words on Vulkan, MSL text and entry
names on Metal):
`create_instance`, `open`, `close`, `swapchain`, `size`, `format`,
`device_handle`, `buffer`, `buffer_free_on`, `write`, `read`, `texture`,
`texture_write`, `texture_read`, `texture_free_on`, `sampler`,
`sampler_free_on`, `target`, `target_window`, `prog_load`, `prog_free`,
`stage_mark`, `bind_uniform`, `bind_storage`, `bind_texture`,
`bind_sampler`, `bind_push`, `dispatch`, `draw` (with `blend` and
`depth`), `flush`, `present_begin`, `submit_begin`, `frame_fence`, `wait_fence`,
`frame_done`, `frame_number`, `last_profile`, `capture`, `captured`, and
the types `Device`, `Buf`, `Tex`, `Prog`, `Stage`, `Wsi`, `Error`.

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
likewise, and opens the render pass on the target (§10.8: a texture of
`gpu.target`, or the swapchain image it acquires once a frame), the
frame's first into it cleared black and its depth 1, a later one loading
them, with the viewport flipped so that clip space has +y up (the
decisions); a dispatch after a draw ends the pass.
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

std has no window toolkit (doc.pdf). Anything with the four methods is
a surface: `vk_extensions(&self) -> Names` (the window system's instance
extensions, an array of C strings and its length, as SDL3's
`SDL_Vulkan_GetInstanceExtensions` gives it), `vk_surface(&self,
instance: u64) -> u64` (the `VkSurfaceKHR` it makes, 0 when it cannot),
`metal_layer(&self) -> usize` (its `CAMetalLayer`, as SDL3's
`SDL_Metal_GetLayer` of `SDL_Metal_CreateView` gives it, 0 when it has
none; task 93) and `pixels(&self) -> Size`. `gpu.open` asks the one the
backend draws through (`gpu.engine()`: `ENGINE_SPIRV` the first two,
`ENGINE_MSL` the layer); a window answers the other's with 0. A program
asks `gpu.engine()` which window to make (SDL's `SDL_WINDOW_VULKAN` or
`SDL_WINDOW_METAL`: a Vulkan window makes SDL load the Vulkan loader). The
particle gate's `Window` is SDL3's, through bindgen: `SDL_init.h`,
`SDL_video.h` and `SDL_events.h` as the module `c.sdl` (committed as
`mote bindgen` wrote it), and `SDL_vulkan.h`'s three functions and
`SDL_metal.h`'s three declared by hand, since their handles are raw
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

- `test/spirv/*.mt` (golden, `mote check --shaders --host macos-aarch64
  --shader-engine spirv`, the Vulkan engine where Metal is the default):
  the five test shaders of docs/shader.md (the particles, blur,
  histogram, textured and the handle's), `ints.mt`, Lane Mote's
  integer rules (task 93), and `features.mt`, what the conformance tests
  added (§10.9), each loaded on a device so that
  its engine lowers it: the lane AST, then each stage's module as text
  with its words and FNV-1a checksum, then the handle's source.
  `err_bind_type.mt`: a uniform of the wrong struct, a host array and a
  buffer of the wrong element type bound on the Vulkan engine, each a
  compile error; `err_fixed.mt`: q<I,F> lanes refused, naming the engine;
  `err_push_size.mt`: a push block over 128 bytes refused (§4.1).
- `test/spirv/fixture.sh MOTE ROOT` (needs spirv-tools; not in the
  suite): assembles each stage's text with `spirv-as
  --preserve-numeric-ids`, checks the bytes against the checksum (the
  generator word zeroed: spirv-as writes its own), that `spirv-dis
  --raw-id` writes the text back, and runs `spirv-val --target-env
  vulkan1.1`; it writes `test/spirv/fixtures.txt`, a line a stage with
  its words, checksum and result. `test/spirv/run.sh` (in the suite)
  holds each golden's stages to that file: a module that changed is a
  failure until fixture.sh has validated it again. So CI never runs the
  tool, and every module it accepts is one spirv-val passed.
- `test/format/many/`, `test/host/f32_far/`, `test/comptime/budget/capped.mt`,
  `test/types/ok_raw_ptr_alias.mt`, `err_raw_ptr_alias.mt`,
  `test/cparse/decl/wchar.h`, `test/bindgen/` (the opaque records'
  sizes): the fixes this task needed on the way.

## 9. The particle gate (`test/hw/gpu/`)

`test/hw/gpu/particles` is doc.pdf's demo: the shader `particles` (its
compute stage with two additions, a bounce off the edges of clip space
and a life that wraps, so that the particles stay in view for the run;
doc.pdf's fall out of it in under a second, and its verbatim shader is
the golden `test/spirv/particles.mt`), 10 000 particles stepped by a
dispatch of 157 groups and drawn as 10 000 instanced 4-vertex triangle
strips, through a swapchain from SDL3's window, in doc.pdf's loop:
`sh.bind(frame = &frame, ps = &mut buf)`, `sh.dispatch(step, groups =
…)`, `sh.draw(corner, shade, instances = N, vertices = 4, topology =
TriangleStrip)`, `await dev.present()`. SDL3 is bound by `mote bindgen`
of `SDL_init.h`, `SDL_video.h` and `SDL_events.h` (`src/c/sdl/sdl.mt`,
committed as bindgen wrote it, with a golden line on top), and the window
is a `gpu.Surface` (§6). Its arguments: the frames to run (0: until the
window closes or Escape) and a path for frame 120 as a PPM.
`test/hw/gpu/compute` is doc.pdf's step alone, 100 dispatches over
10 000 particles, compared with the same step in plain Mote on the CPU:
every particle's bytes agree (the lane's NoContraction, §4.3).

`test/hw/gpu/run.sh MOTE ROOT [SECONDS]` (not in the suite: a window on
the desktop) runs the compute check, the demo for 300 frames with frame
120's lit pixels counted, and `mote prof --gpu` of the demo for SECONDS
(20), holding the frame rate to 60 fps on a Mac; with `UPDATE=1` it writes
`test/hw/gpu/HOST[-LABEL].frames.log` and `.report.txt`. On Linux it
uses SDL3's offscreen video driver, whose Vulkan surface is the driver's
`VK_EXT_headless_surface`, so the same program runs without a display.

The logs committed (§7's format):

- `macos-aarch64.frames.log`: the Mac's M5 through MoltenVK 1.4.2 and
  Homebrew's loader, on the user's desktop (an external display; FIFO
  presentation, so the rate is the display's).
- `linux-x86_64-lavapipe.frames.log`: the same program built for
  linux-x86_64 and run on the x86-64 box's Debian 13 with Mesa 25.0's
  lavapipe (software Vulkan 1.3) and SDL3 3.2 offscreen: a software
  driver's verification (compute bit for bit, frame 120 drawn, every
  frame presented), not a frame rate; frame 120 differs from the Mac's in
  20 of its 2.7 million bytes (rasterisation at the quads' edges). The
  linux-aarch64 build ran the compute check on lavapipe too, in a Debian
  12 container of the podman machine with Mesa installed for the run
  (`--wake epoll`: the container refuses io_uring); Debian 12 has no SDL3,
  so the demo itself ran on the x86-64 box only.

## 10. The Metal engine and std.gpu over Metal (task 93)

The plan: "hal/engines/msl.mt emits Metal Shading Language source from
the lane AST (text, compiled by the OS at load), and std.gpu's Metal
backend reaches the Objective-C API through the C runtime (objc_msgSend
and friends via bindgen) … Done: the particle demo on the Mac at 60 fps
without MoltenVK; MSL golden for the test shaders." Task 91 left Metal an
optimisation; task 93 makes it macOS's default engine.

### 10.1 Which engine, which backend, which libraries

The host manifest lists its GPU engines (`pub const GPU: [GpuEngine; N]`,
`hal.host.GpuEngine { name, backend, libs }`, docs/shader.md §11.1), the
first the default:

| host | GPU |
|---|---|
| macos-aarch64 | `msl` (`gpu.metal`: `objc Metal QuartzCore Foundation`), `spirv` (`gpu.vulkan`: `vulkan`) |
| linux-aarch64, linux-x86_64 | `spirv` (`gpu.vulkan`: `vulkan`) |

(windows-x86_64 lists none yet: task 92's; its `CAPS.gpu` picks `spirv`
as before.) The program's engine is `--shader-engine`, else `[shader]
engine`, else the first (docs/shader.md §11.1). Its backend is the module
`gpu.backend` names: `std/gpu/gpu.mt` and `wait.*.mt` write `use
gpu.backend`, and the module loader resolves that name to the engine's
backend (`find_module_named`, src/module.c, from `program.gpu_backend`,
which the driver sets from the host's GPU and loads the program again
when it changes, as it does for a family's files: `gpu_backend_of`,
src/driver.c; `gpu.vulkan` when none is known). The backend's libraries
are its own: after the pipeline, an image that keeps an import of a
module `gpu` or `gpu.*` gets the engine's `libs` added to its needed
list (`host_add_gpu_libs`, src/host.c), resolved by `LIBS` (the Metal
frameworks by their install names in the dyld shared cache:
`/usr/lib/libobjc.A.dylib`,
`/System/Library/Frameworks/Metal.framework/Versions/A/Metal`,
`…/QuartzCore.framework/Versions/A/QuartzCore`,
`…/Foundation.framework/Versions/C/Foundation`). So a Metal image loads
no Vulkan library and a Vulkan image no Metal (`test/msl/run.sh` holds
`mote size`'s `needed:` line to it). `mote check --manifest` prints the
list (`gpu (2): msl (gpu.metal: …), spirv (gpu.vulkan: vulkan)`).

### 10.2 The MSL emitter (`std/hal/engines/msl/lower.mt`)

One source per shader, `#[comptime]` text: a prelude, the gpu structs,
then each stage as a function `mote_STAGE` (`kernel`, `vertex`,
`fragment`). The OS compiles it when the shader is loaded (§10.3), so
the compiler needs no Metal toolchain (a Mac without Xcode's has none).

- **Exact arithmetic** (docs/shader.md §7.1, §12.4). Every operation is
  a statement of its own, `const T tN = a op b;`, and the source begins
  `#pragma METAL fp contract(off)`: Metal's compiler, even with fast math
  off (`MTLMathModeSafe`), fuses `a * b + c` of one expression into a
  fused multiply-add (measured on the M5: every one of 1024 cases), and
  neither a separate statement nor the pragma alone lets it. `dot`,
  `length`, `normalize`, `cross`, `mix` and the matrix products are
  written out in the CPU-lanes engine's order (left-to-right sums of
  products, `a + (b - a) * t`, `a / sqrt(dot(a, a))`); `sqrt`, `sin`,
  `cos` are `precise::`; `min`, `max`, `clamp` and `abs` are the CPU
  engine's selects (`a < b ? a : b`, `x < 0 ? -x : x`), not Metal's
  `fmin` (whose NaN and -0 differ).
- **Integers.** A signed `+ - *` and negation go through the unsigned
  bits (`as_type<int>(as_type<uint>(a) + as_type<uint>(b))`: C++ leaves a
  signed overflow undefined, and the compiler may use that); `/` and `%`
  are the prelude's `mote_udiv`, `mote_urem`, `mote_sdiv`, `mote_srem`
  (0 by 0, a signed quotient by -1 the negation and its remainder 0); a
  shift's count is `& 31u` and a signed left shift is made on the bits;
  `f32 as i32` is `mote_f2s` (clamped, 2^31 and up 2147483647, NaN 0),
  `as u32` `mote_f2u` (2^32 and up 4294967295); between i32 and u32
  `as_type`, a bool `select(0, 1, b)`. A literal is its bits
  (`as_type<float>(0x3c23d70au)`, `0x…u`), never decimal text the
  compiler would read again.
- **Layout.** A gpu struct is std430 (docs/shader.md §3.2): each field at
  its offset behind explicit `uchar padK[n]`, a 3-lane vector a
  `packed_float3` (12 bytes; `float3` is 16), the tail padded to the
  struct's size, and `static_assert(sizeof(S) == SIZE, "std430")`, so the
  OS's compiler checks the layout the CPU writes. A packed field is read
  through its unpacked type.
- **Bindings.** Only those the stage uses, as entry parameters: a uniform
  `constant S& b_NAME [[buffer(SLOT)]]`, a storage buffer `device T*`
  (`const device` when the stage does not write it), push `constant S&`
  at `[[buffer(30)]]`, a texture `texture2d<float|uint, access::…>`
  (`sample` when sampled, else `read`, `write` or `read_write` as the
  stage uses it) at `[[texture(SLOT)]]`, a sampler at
  `[[sampler(SLOT)]]`. A storage buffer's length (`b.len()`) is its bytes
  over its element stride, the bytes from `constant uint* mote_len
  [[buffer(29)]]`, which the backend sets at each dispatch and draw; a
  read past it gives 0 and a write or `atomic_add` past it is dropped (a
  guard on the binding's index), the robustness Vulkan's
  robustBufferAccess gives, where Metal gives none.
- **Inputs.** `id`, `local_id`, `workgroup_id`: `thread_position_in_grid`,
  `thread_position_in_threadgroup`, `threadgroup_position_in_grid` (their
  x); a vertex stage's `id` and `v`: `instance_id` and `vertex_id`; a
  vertex stage's result a struct `mote_V_out` (`float4 pos
  [[position]]`, `float psize [[point_size]]` set to 1, so that a point
  list's points are a pixel, varying k `vK [[user(locnK)]]`), a fragment stage's
  inputs `mote_F_in [[stage_in]]` (`flat` unless f32; `pixel` its
  `[[position]]`), its colour the `float4` it returns. Clip space has +y
  up, Metal's own (§5.4).
- **Control flow.** `if`/`else`, `for` (the bounds evaluated once, before
  the loop), `return`, `break`, `continue` as C++ writes them; a `match`
  a chain of `if`s (a C++ `switch` would take a lane's `break` for its
  own); `a && b`, `a || b` evaluate b only when it decides. A swizzle of
  several lanes written (`v.yw = e`, `v.xz += e`) is a store a lane
  (`lanes_store`), the value computed once, as the spirv engine's (§4.1).
- **Intrinsics.** `sample` with an implicit level in a fragment stage and
  `level(0.0f)` elsewhere, `read`/`write` at `uint2` coordinates (a
  one-channel format's `.x`, a value written as its 4 lanes),
  `atomic_add` `atomic_fetch_add_explicit` on the element cast to
  `device atomic_int`/`atomic_uint` (relaxed, as SPIR-V's device scope
  with no semantics), `barrier` `threadgroup_barrier(mem_device |
  mem_threadgroup)`, `subgroup_sum` `simd_sum`.
- **Names.** A local `NAME_K` (the lane AST's index), a temporary `tK`, a
  binding `b_NAME`; a field keeps its name unless C++ or Metal reserves
  it (`half`, `kernel`, `device`, …: `NAME_`).
- **Refusals**, at the user's token naming the engine: `q<I,F>` (`q<I,F>
  lanes are the CPU-lanes engine's: engine 'msl' has no fixed point`, at
  the binding, `test/msl/err_fixed.mt`); a storage binding takes
  `&gpu.Buffer<T>` (`… on engine 'msl', whose storage is GPU memory`,
  `test/msl/err_bind_type.mt`); a push block of more than 4096 bytes, what
  `setBytes:length:atIndex:` takes (`engine 'msl' takes a push block of
  at most 4096 bytes (Metal's setBytes); bind a larger struct as a
  uniform`, `test/msl/err_push_size.mt`; the spirv engine's bound is
  Vulkan's 128, §4.1).

### 10.3 The engine and the handle (`std/hal/engines/msl/engine.mt`)

`lower(h, l) -> Image { source, msl }`: the MSL and the handle's Mote
source, which the compiler compiles with the shader's module
(docs/shader.md §13), as the spirv engine's (§4.4) with `use gpu.metal as
S__mtl` and: `static S__MSL: [u8; N]` (the source, zero-terminated),
`static S__NAMES` (each stage's entry name, zero-terminated),
`S__STAGES: [S__mtl.Stage; n]` (`kind`, `name` its offset in the names,
`workgroup`), `S__KINDS`, the topologies as `MTLPrimitiveType` (point 0,
line 1, line strip 2, triangle 3, strip 4), `S__draw_V_F` passing `blend`
and `depth` to `gpu.metal.draw`, `S__submit` std.gpu's `flush` (§10.8),
and `S__load` calling `gpu.metal.prog_load(dev,
&S__MSL, &S__NAMES, &S__STAGES, &S__KINDS, push)`. `dump` prints `msl: L
lines, B bytes, fnv1a H` and the source, indented, under the lane AST;
then `mote check --shaders` prints the handle's source.

### 10.4 The Objective-C binding (`std/gpu/objc/objc.mt`)

Made from `mote bindgen objc/objc.h objc/runtime.h objc/message.h --abi
aarch64` over the macOS SDK's headers (with the macros clang predefines
for them, `-D__arm64__ … -D__OBJC_BOOL_IS_BOOL=1 -DTARGET_OS_OSX=1`, the
command in its header) and cut to what the backend calls, with gpu.vk's
decision (§5.2): an object, a class and a selector are a `usize`.
`objc_msgSend` is declared `void objc_msgSend(void)` by the header and
called cast to each method's type: in Mote, one declaration per shape of
call, all bound to the one symbol by `#[link_name("objc_msgSend")]` on
their block (docs/cabi.md §4.1): `msg`, `msg1`…`msg4` (ids, NSUIntegers,
pointers), `msg_bool` (a BOOL result, its low byte read), `msg_f64`,
`msg_size`/`msg_set_size` (CGSize, an HFA in d0, d1),
`msg_clear`/`msg_set_clear` (MTLClearColor, d0–d3), `msg_dispatch` (two
MTLSize, 24 bytes each, by reference), `msg_replace` (MTLRegion),
`msg_blit` (eleven arguments, three on the stack), `msg_range` (NSRange
in two x registers). arm64 has no `objc_msgSend_stret` or `_fpret`: a
struct comes back as the C ABI returns it, which the AArch64 backend does
for an extern call (docs/cabi.md §4.2). Helpers: `sel("name\0")`
(`sel_registerName`), `class("Name\0")` (`objc_getClass`), `new`
(`[[C alloc] init]`), `string` (an NSString, the caller's to release),
`retain`, `release`, `pool`/`drain` (an NSAutoreleasePool).

### 10.5 The backend (`std/gpu/metal/metal.mt`)

The interface of §5.1 over Metal:

- **The device.** `create_instance` makes nothing (0); `open` takes
  `MTLCreateSystemDefaultDevice()` and a command queue, and with `prof`
  a counter sample buffer per frame (§10.6); `swapchain` configures the
  window's `CAMetalLayer` (`setDevice:`, `BGRA8Unorm`, `framebufferOnly`
  off for capture, `setDrawableSize:` a CGSize, read back by
  `drawableSize`).
- **Buffers** are `newBufferWithLength:options:` in shared storage (the
  CPU's and the GPU's on Apple silicon), `write`/`read` copies through
  `contents`; a command buffer retains what it uses, so `buffer_free_on`
  releases at once. **Textures**: `texture2DDescriptorWithPixelFormat:…`
  (std.gpu's VkFormat mapped to its MTLPixelFormat), shared, read, write
  and render target; `replaceRegion:mipmapLevel:withBytes:bytesPerRow:`
  in, `getBytes:bytesPerRow:fromRegion:mipmapLevel:` out (`texture_read`,
  §10.8). **Samplers**: min and mag filter, clamped to the edge.
- **Shaders.** `prog_load` compiles the source with
  `newLibraryWithSource:options:error:`, the options `MTLMathModeSafe`
  and precise functions where the OS has them (macOS 15), else
  `fastMathEnabled = NO`; a refusal prints the compiler's message on
  stderr (`mote: gpu.metal: …`) and is `Error.Pipeline`. Each stage's
  function by its name, a compute stage's pipeline state at once, refused
  (`Error.Pipeline`, the reason on stderr) when the device runs fewer
  threads a threadgroup of it than the stage's workgroup
  (`maxTotalThreadsPerThreadgroup` of the pipeline state: the device's
  fact at run time, not a guess); a render pipeline state at a draw's
  first (vertex, fragment, topology, blend, the target's pixel format),
  kept, blending as gpu.vulkan's, the depth attachment's format D32 (every
  pass has one, §10.8).
- **Frames** (FRAMES = 2): the first command after a present or submit
  makes the frame's autorelease pool and command buffer (retained). A
  uniform's bind copies into the frame's 64 KB shared ring at a
  256-aligned offset; storage, textures and samplers are kept per slot. A
  dispatch is a compute encoder of its own, so what one writes the next
  reads (Metal orders a command buffer's encoders and tracks the
  buffers' hazards: gpu.vulkan's barrier); the bindings are set on it
  (`setBuffer:offset:atIndex:`, the lengths by `setBytes:` at 29, push at
  30), then `dispatchThreadgroups:threadsPerThreadgroup:` with the
  stage's workgroup. The draws into a target share one render encoder
  into it (§10.8: a texture of `gpu.target`, or the layer's
  `nextDrawable`, whose size is read from the layer again at the frame's
  first draw, so that it follows a resized window), the frame's first pass
  into it clearing it black and its depth 1, a later one loading them; a
  draw's depth-stencil state is less and written with `depth`, always and
  not written without; the bindings set for both stages,
  `drawPrimitives:vertexStart:vertexCount:instanceCount:`. `flush` (the
  handle's `submit()`) commits the command buffer and goes on in a new one
  of the same queue, checked when the frame's is. `present`
  ends the encoder (a frame that drew nothing still clears and
  presents), blits the drawable into the capture buffer when asked
  (§5.7), `presentDrawable:`, `commit`, drains the pool and moves to the
  other frame; `frame_fence` is the frame's command buffer, `wait_fence`
  its `waitUntilCompleted` (on std.gpu's wait thread, §5.5) and
  `frame_done` reads its timestamps and releases it; a command buffer
  that did not complete ends the program with its error (§5.6). The
  layer presents in step with the display (its `displaySyncEnabled`).

### 10.6 `mote prof --gpu` on Metal

Apple silicon samples the timestamp counter set at stage boundaries,
not at dispatch boundaries (`supportsCounterSampling:`), and its GPU
timestamps are nanoseconds (sampleTimestamps:gpuTimestamp:'s two clocks
advance together, measured on the M5). Each compute encoder is made
from an `MTLComputePassDescriptor` whose sample buffer attachment
samples the frame's first encoder's start (mark 0) and each encoder's
end (the dispatch's stage), a render pass's from
`MTLRenderPassDescriptor`'s (the end of its fragment stage, the mark of
its last draw's vertex stage); `frame_done` resolves them
(`resolveCounterRange:`) into §7's profile, ns from the frame's start. A
device without the set writes `gpu 0`, as gpu.vulkan without
timestamps.

### 10.7 Tests and the gate

- `test/msl/*.mt` (golden, `mote check --shaders --host macos-aarch64`):
  the five test shaders, `ints.mt` and `features.mt` (what the
  conformance tests added: vector storage buffers, swizzle stores, a
  matrix uniform and a built matrix, the written-out intrinsics, a call as
  a stage's result, the point size, LineStrip, depth, submit), each
  stage's MSL (§10.2) and the handle's source; `err_fixed.mt`,
  `err_bind_type.mt`, `err_push_size.mt`; `err_engine_cli.mt`
  and `err_toml_engine/` (an engine the host does not offer, from the
  command line and from mote.toml); `toml_spirv/` (`[shader] engine =
  "spirv"` on macOS).
- `test/msl/fixture.sh MOTE ROOT` (a Mac; not in the suite): builds
  `test/msl/mslc.m` with the system's compiler (a test-only tool, as
  spirv-val is for SPIR-V), takes each golden's source from its dump,
  checks its bytes and FNV-1a, compiles it as `prog_load` does and makes
  every kernel's pipeline state, and writes `test/msl/fixtures.txt`.
  `test/msl/run.sh` (in the suite) holds each golden's `msl:` line to it,
  and `mote size`'s `needed:` of the Metal and the Vulkan builds to
  §10.1.
- `test/hw/host/hfa` and `test/types/*link_name*` (docs/cabi.md §4).
- `test/hw/gpu/run.sh MOTE ROOT [SECONDS]` runs, on a Mac, each engine:
  Metal (the default) and Vulkan through MoltenVK (`--shader-engine
  spirv`). For each: `test/hw/gpu/compute` (the particle step bit for bit
  and the 64 integer cases of `ints` against plain Mote), the demo's
  frame 120 with its lit pixels counted, and `mote prof --gpu` at 60 fps
  or more. For Metal also: the image's `LC_LOAD_DYLIB`s (`otool -L`)
  hold no Vulkan loader or MoltenVK, and the demo runs with the loader
  hidden (`VK_ICD_FILENAMES`, `VK_DRIVER_FILES`, `SDL_VULKAN_LIBRARY`
  pointing nowhere) under `DYLD_PRINT_LIBRARIES=1`, whose list of every
  image dyld loaded, `dlopen`s included, has none. The logs:
  `test/hw/gpu/macos-aarch64-metal.frames.log` and `.report.txt` (Metal)
  beside task 91's `macos-aarch64.frames.log` (MoltenVK).
- The async main of a host program ends with status 0 whatever it
  returns (docs/exec.md §16), so `compute` and `particles` end through
  `hal.host.end(N)` on a failure, which the script reads.

### 10.8 Render targets, depth, texture readback, submit (both GPU backends)

What the handle API promises beyond task 93's particle demo, on Metal and
on Vulkan alike (doc.pdf's handle: `draw(vertex, fragment, instances,
vertices, topology, blend, depth)`, `submit()`, `readback`):

- **Render targets.** `gpu.target(&mut dev, &tex)` makes the texture the
  target of the draws that follow, until `gpu.target_window(&mut dev)` or
  another target; the handle's `draw` keeps its arguments (the target is
  the device's, as the window is). The first draw into a target in a
  frame (after `target`, and in each frame after that) clears it black
  and its depth to 1, a later one adds to it. Its format is one a
  fragment stage's `simd<f32, 4>` colour is written to: f32x4, u8x4, f32;
  a u32 texture is refused at run time (`target` gives false and changes
  nothing: the format is the texture's, not the type's). So a device with
  no window (`open_compute`) draws, which the suite does (§10.9). Metal:
  every texture is made with `MTLTextureUsageRenderTarget`, the render
  encoder's colour attachment is the texture; Vulkan: `COLOR_ATTACHMENT`
  usage, a framebuffer per target (eight kept), a render pass per (format,
  colour loaded, depth loaded, window or texture), the texture in
  `GENERAL` throughout (every texture is moved there when it is made, so
  that a compute stage may write one nothing was copied into).
- **A draw with nowhere to go**, no target and no window, ends the
  program saying so (`mote: gpu.metal: a draw with nowhere to draw: the
  device has no window (open_compute) and no target (gpu.target)`, and
  `gpu.vulkan`'s), where task 93's dropped it without a word.
- **Depth.** Every render pass has a D32 depth attachment of the target's
  size (the window's made with its swapchain, a texture target's with its
  framebuffer); `depth = true` tests less and writes, `depth = false`
  neither. Clip z is [0, 1] on both APIs.
- **Blend.** `blend = true` is alpha blending (source × α + destination
  × (1 − α), the alpha the source's), as before; `false` opaque.
- **Topologies.** `PointList` (a point is a pixel: the stage's point size
  1), `LineList`, `LineStrip` (added: both APIs have it), `TriangleList`,
  `TriangleStrip`.
- **Texture readback.** `gpu.read_texture(&tex, &mut dev, &mut bytes)`
  copies the texels out, rows from the top, on the spot: what a submit or
  a present finished wrote (a render target, a storage texture a compute
  stage wrote). Metal: `getBytes:` of the shared texture; Vulkan: a copy
  into a staging buffer after everything submitted before.
- **submit().** The handle's `submit()` is std.gpu's `flush`: what is
  recorded starts on the GPU now, without waiting; a later present,
  submit or readback still waits for everything before it. Metal commits
  the command buffer and goes on in a new one of the queue (each checked
  when the frame is); Vulkan submits the command buffer without a fence
  and goes on in another of the frame's (eight a frame, then the queue
  drains), the frame's fence covering both, the acquired image's
  semaphore waited for by the first submit that draws into it.
- **The window's size.** Metal reads the layer's drawable size at each
  frame's first draw into the window, so the swapchain follows a resized
  window (SDL resizes a window's layer), and the capture buffer is made
  again when it grew; Vulkan remakes its swapchain on an out-of-date or
  suboptimal present (§5.4).

### 10.9 Conformance: every construct on every engine (`test/gpu/`)

`test/gpu/run.sh MOTE ROOT` (in the suite) builds three programs and
holds what they print, line by line, to `test/gpu/expected/` with
`test/gpu/compare.awk`: an `exact` line bit for bit, `ulp N` within N
ulps, `abs E` (a value times 10^9) within E, `ftz` the same or the
expected subnormal flushed to the zero of its sign, `device` the engine's
own (not compared); a NaN prints as `nan`, a float otherwise as its bits.

- `test/gpu/lanes`: seven shaders loaded together over eleven buffers,
  dispatched and read back (§1 of its source lists what each covers),
  built with `--shader-engine cpu_lanes`, `msl` and `spirv`. Its expected
  lines are the CPU-lanes engine's (`UPDATE=1` writes them from it): so
  Metal and MoltenVK are held to the CPU engine, and the CPU engine on
  macos-aarch64, linux-aarch64 (MOTE_CONTAINER) and linux-x86_64
  (MOTE_CONTAINER_AMD64) to one another. The tolerances, where Lane Mote's
  semantics allow them: `sqrt` and what divides by it (length, normalize)
  within 2 ulps (the CPU runtime's sqrt is within an ulp, docs/shader.md
  §12.2; the GPUs' correctly rounded); `sin`, `cos` within 5 × 10^-7
  (Cephes' on the CPU, within 2^-22; the GPUs' precise ones); subnormals
  `ftz` (an Apple GPU flushes f32 subnormal results to zero: Metal's and
  MoltenVK's alike; the CPU keeps them); the subgroup's size `device` (4
  lanes on the CPU, 32 on the M5), each subgroup's sums checked in the
  program against it. Everything else is bit for bit.
- `test/gpu/draw` (msl, spirv): draws into f32x4 textures read back,
  checked in the program and printed: two triangles covering the target,
  the pixel input (each pixel's centre, and the depth), +y up, an f32
  varying across the target (within 4 ulps: the rasteriser's
  interpolation) and a flat u32 one, a point list, a line list and a
  line strip, alpha blending, depth in either order and without, a u8x4
  texture sampled (nearest; unorm8 to f32 within an ulp), storage
  textures (f32x4 and u32 written by a compute stage, u8x4 read), two
  targets in one frame with a `submit()` between; and `draw nowhere`.
  Its expected lines are Metal's; MoltenVK's are bit for bit the same.
- `test/gpu/layer` (msl, spirv): the window path with no window. On
  Metal the surface is a `CAMetalLayer` of the program's own, in no
  window; on Vulkan a headless surface (`VK_EXT_headless_surface`,
  MoltenVK's), so the swapchain, the render pass into its image with its
  depth, `present` and `capture` run as with a window: a frame drawn,
  captured and presented, a frame that draws nothing; on Metal also the
  layer resized (`setDrawableSize:`, as SDL does to a window's): the
  captures' sizes and pixels (`expected/layer.txt`, `layer-spirv.txt`).

No window opens; the windowed gate stays `test/hw/gpu/run.sh` (§9, §10.7).

**The audit.** Every Lane Mote construct, intrinsic, binding, stage and
handle operation of doc.pdf and docs/shader.md, on the three engines,
after this work (works / refused / differs by the hardware), with what
was wrong before it and the test that holds it now (`L` test/gpu/lanes,
`D` test/gpu/draw, `Y` test/gpu/layer, `F` test/msl and test/spirv's
`features.mt` goldens, `E` an `err_*` golden):

| construct | msl | spirv | cpu_lanes | before | test |
|---|---|---|---|---|---|
| `let`, `var`, assignment, `op=` | works | works | works | | L |
| `if` / `else if` / `else`, varying per lane | works | works | works | | L |
| `match` (several values an arm, `_`) | works | works | works | | L |
| bounded `for`, varying bound, `break`, `continue` | works | works | works | | L |
| `return` (a lane's early one; a stage's result) | works | works | works | | L, D |
| a swizzle of several lanes written (`v.yw = …`, `+=`) | works | works | works | msl, spirv: "not a place" | L, F |
| a call as the stage's last expression (`{ sample(t, s, uv) }`) | works | works | (no textures) | std.shader: "can end without a value" | D, F |
| bool, i32, u32: wrapping `+ - *`, `/ %` by 0 and by −1, shifts mod 32, `& \| ^ ~`, comparisons, `&& \|\| !` | works | works | works | | L |
| f32 `+ - * /`, comparisons (NaN, −0) | works | works | works | spirv on MoltenVK: fast math (a division an ulp off, −0 lost in a product) | L |
| f32 subnormals | flushed (Apple GPU) | flushed (Apple GPU) | kept | | L (`ftz`) |
| `as` between f32, i32, u32, bool; vectors lane-wise (saturating, NaN 0) | works | works | works | | L |
| `simd<T, 2..4>` of f32, i32, u32: construction, splat, swizzles, lane read and write, arithmetic | works | works | works | | L |
| `mat<f32, N, M>`: × vector, × matrix, × f32, `mat(…)`, a column `m[k]`, a uniform's matrix | works | works | works | spirv: the driver's `OpMatrixTimes*` (fused on MoltenVK); a uniform matrix invalid SPIR-V without `uniformBufferStandardLayout` | L, F |
| lane-local arrays `[T; N]`, read and written at a varying index | works | works | works | | L |
| gpu structs: built, copied, fields | works | works | works | | L |
| `q<I,F>` lanes | refused | refused | works | | E (`err_fixed`) |
| workgroup (threadgroup) memory | — | — | — | not a Lane Mote construct (doc.pdf has none; `barrier` orders storage) | |
| `dot`, `length`, `normalize`, `cross`, `mix` | works | works | works | spirv: the driver's (FMix an ulp off on MoltenVK) | L |
| `sin`, `cos` | within 5e-7 | within 5e-7 | Cephes' | | L (`abs`) |
| `sqrt` | within 2 ulps | within 2 ulps | within an ulp | | L (`ulp`) |
| `abs`, `min`, `max`, `clamp` (scalars, vectors, a scalar bound) | works | works | works | spirv: `FAbs`, `FMin`… (−0 and NaN differ); cpu_lanes: a vector's NEON or SSE min and max (a NaN went differently on each host) | L |
| `floor` | works | works | works | cpu_lanes: floor(−0) was +0 | L |
| `sample(t, s, uv)` (fragment: implicit level; else level 0) | works | works | refused | | D, F |
| `t.read(c)`, `t.write(c, v)` (f32x4, u8x4, f32, u32) | works | works | refused | spirv: a texture nothing was copied into stayed UNDEFINED | D |
| `atomic_add` (i32, u32 fields) | works | works | works | | L |
| `barrier` | works | works | works | | L |
| `subgroup_sum` | the device's subgroup (32) | the device's (32) | 4 lanes | | L (`device`) |
| `uniform` | works | works | works | | L |
| `storage [T]`, `&[T]`, `.len()` of structs and scalars | works | works | works | | L |
| `storage` of `simd<T, N>` elements | works | works | works | msl, spirv: the handle's bind took `Buffer<u32>` | L, F |
| `push` | works (≤ 4096 bytes) | works (≤ 128 bytes) | works | msl: a push block over 128 bytes overran the backend's copy | L, E (`err_push_size`) |
| `texture<f32x4\|u8x4\|f32\|u32>` sampled, storage | works | works | refused | | D |
| `sampler` (nearest, linear) | works | works | refused | | D |
| `compute` (workgroup 1..1024; `id`, `local_id`, `workgroup_id`) | works | works | works | | L |
| `vertex`, `fragment`; f32 varyings smooth, integer ones flat; `pixel` | works | works | refused (draw) | | D |
| `load` | works | works | works | | L |
| `bind` | works | works | works | cpu_lanes: a std.gpu buffer was a compile error in the generated code | L, E (`err_bind_gpu_cpu`) |
| `dispatch` | works | works | works | | L |
| `draw` `TriangleList`, `TriangleStrip`, `LineList` | works | works | refused | | D |
| `draw` `PointList` | works | works | refused | a point's size undefined | D |
| `draw` `LineStrip` | works | works | refused | no such name | D, F |
| `draw` `blend = true` | works | works | refused | | D |
| `draw` `depth = true` | works | works | refused | ignored on both | D, F |
| `submit()` | works (a flush) | works (a flush) | (nothing to submit) | a no-op on both | D, F |
| `present`, a frame that draws nothing | works | works | (nothing to present) | | Y, gate |
| `readback` | works | works | works | | L |
| `open_compute` (no window) | works | works | works | cpu_lanes: no std.gpu backend | L |
| several shaders and buffers at once | works | works | works | | L (7 shaders, 11 buffers) |
| textures as render targets (`gpu.target`) | works | works | refused | missing | D |
| texture readback (`gpu.read_texture`) | works | works | works (a copy) | missing | D |
| a draw with no target and no window | ends the program, saying so | likewise | refused (draw) | dropped without a word | D (`nowhere`) |
| a resized window | follows the layer | swapchain remade (§5.4) | — | msl: the size read once | Y (msl); spirv not run without a window |
| `capture` | works | works | — | | Y, gate |
| `mote size --shader`, `mote prof --gpu` | works | works | works / — | | test/msl/size.mt, gate |

**What the hardware cannot do, and the compiler says so** (at the
user's line, naming the engine): `q<I,F>` lanes on msl and spirv; a push
block over 4096 bytes on msl, 128 on spirv; textures, samplers and draws
on cpu_lanes. At run time, from the device: a compute stage whose
workgroup is more than the device runs a threadgroup of it (Metal's
`maxTotalThreadsPerThreadgroup` of the pipeline, `Error.Pipeline` at the
load); a u32 texture as a render target (`gpu.target` is false). What the
hardware does differently, and stays: f32 subnormals flushed on an Apple
GPU (both GPU engines; a lane's subnormal is the zero of its sign there),
the subgroup's width, and an out-of-range storage index (a CPU engine
traps, a GPU reads 0 and drops the write, docs/shader.md §7.4).

**Not done**: no validation layer was installed on the Mac
(`VK_LAYER_KHRONOS_validation`), so the Vulkan paths were checked by
their results on MoltenVK and spirv-val, not by the layer; a resized
window on Vulkan is not run without a window (a headless surface has no
size of its own to change); the RP2350's stage simd
does not rewrite `[v; N]` of a vector it splits (an internal error, as
before; docs/simd.md §5.3).

## 11. std.gpu over the CPU-lanes engine (`std/gpu/cpu/cpu.mt`)

docs/shader.md §11.1: every host runs the CPU-lanes engine, chosen by
`[shader] engine = "cpu_lanes"` or `--shader-engine cpu_lanes` (and the
engine of `mote test`). A program written for a GPU engine, with
std.gpu's device and buffers, now runs there unchanged: on a host the
engine's std.gpu backend is `gpu.cpu` (`shader_pick_engine`,
src/shader.c), which has the interface of §5.1 with no device. A buffer
and a texture are memory of this process (`os.sys.map_anon`: an
anonymous private map on Linux and macOS, `VirtualAlloc` on Windows),
mapped for their life as a GPU backend's are; `set`, `get`, `fill`,
`read_texture` copy through it; `open` and `open_compute` open nothing,
a window gives no surface; `present` and `submit` have nothing to wait
for (a dispatch has finished when it returns, docs/shader.md §14);
`capture` gives false. It imports nothing, so a static Linux image stays
static. When the program loads std.gpu the engine's handle binds
std.gpu's buffers (docs/shader.md §13) and its kernels work on their
values: `gpu.values` / `gpu.values_mut` give a buffer's values as a slice
of the mapping (`hal.host.view_as`, docs/host.md §9.1), which they do on
every backend (Metal's shared memory, Vulkan's host-visible). `test/gpu`
builds its lanes program this way (§10.9), and `test/hw/gpu/compute`
builds and runs with `--shader-engine cpu_lanes` too.
