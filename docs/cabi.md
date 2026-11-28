# The C boundary: `extern "C"`, `c` layout and `#[c_callback]`

Phase 3, task 52. The spec of the C boundary wherever its code is:
`src/parse.c` (the `extern "C" { }` block, raw pointer types),
`src/types.c` (what crosses, `c` layout from the C parser's ABI tables,
`#[c_callback]`, `#[stack_bound]`), `src/check.c` (arguments of an extern
call, `is_null`), `src/calls.c` (the callback as a boundary of `return …
from`), `src/ir_lower.c` and `src/ir.c` (extern functions, `fnaddr`),
`src/opt.c` (callbacks as entry points, the link to a fixed point),
`src/cabi.c` (`[c]` of mote.toml, the link of a program, `mote size
--unsafe`), the Thumb backend's call of a C function (docs/thumb.md
§17) and `mote stack`'s bound (docs/stack.md §13). The linker it uses is
docs/link.md's.

doc.pdf's rule holds throughout: the boundary is where code the compiler
does not check runs inside a Mote image, so everything that crosses it
is visible — declared, typed, counted in `mote size --unsafe`, and
bounded in `mote stack`.

## 1. Declarations

```
extern "C" {
    fn crc32(data: &[u8]) -> u32
    #[stack_bound(128)]
    fn report(value: u32) -> u32
    pub fn shared_with_other_modules() -> i32
}
extern "C" fn one_alone() -> u32
```

An `extern "C"` block declares C functions: each a signature without a
body (one with a body is an error: `the function is C's`), optionally
`pub`, with attributes of its own. The block's attributes apply to every
function in it, before the function's own (so `#[stack_bound]` on the
block is each function's default). A block is not `pub` (its functions
are, one by one). A single declaration `extern "C" fn f(…)` outside a
block is the same thing; one with a body is Mote code exported to C,
`pub extern "C" fn` (docs/export.md §1). The ABI string, when written, must be `"C"`
(`extern function 'f' names no ABI Mote knows: write extern "C"`); a bare
`extern fn f()` is C's too; an extern function is
not async and not generic, and takes no `self` and no defaults (C
passes every argument).

In the tree the block is an `N_EXTERN` item whose list is the functions;
after it, the parser puts a copy of each function into the file as the
other passes read it (`N_FN` with `NF_EXTERN`, op `TOK_KW_EXTERN`, the
block's attributes merged before its own), which the printer and
formatter leave out: `mote fmt` prints the block as written.

The function's C symbol is its declared name, verbatim
(`decl->name`): the name the vendor's documentation uses, whatever
module declares it.

### 1.1 `#[link("NAME")]`

On a host, `#[link("NAME")]` on an `extern "C"` block or function names
the shared library it is imported from: NAME is an entry of `[c] shared`
(docs/host.md §19.1), a short name or a file name as written there. The
block's attribute is each of its functions'. Anywhere else it is an
error (`#[link] belongs on an extern "C" function or block: it names the
shared library the C function is imported from`), and so is any argument
but one non-empty string (`#[link] takes the name of a library of [c]
shared: #[link("user32")]`); a NAME `[c] shared` does not hold is an error
at the function after the pipeline (`#[link("gdi32")] on GetStockObject
names no library of [c] shared: name it there too, as shared =
["gdi32"]`), for the functions the program calls. A Windows image's
import table names each function's DLL, so there it decides the import
(docs/windows.md §2.1); ELF's and dyld's lookups find a function in any
loaded library, so on Linux and macOS it is checked and changes nothing;
a part links C from archives and objects (§7), where the attribute names
nothing and is not looked at.
`ir_func.c_lib` holds NAME, `ir_func.c_dll` the file the driver resolved
(`host_backend_flags`). `test/types/ok_link.mt`, `err_link_place.mt`,
`err_link_arg.mt`, `test/host/shared/err_win/`.

## 2. What crosses

Every type in an extern signature, and in a `#[c_callback]` signature,
must have a C representation; any other is rejected at the declaration
with the type named and why (`parameter 'm' of extern "C" fn set_mode
has type Mode, which has no C representation: an enum has Mote's
layout, and a C enum's size is the compiler's choice; pass its
integer`). What crosses:

| Mote | C |
|---|---|
| `u8`…`u64`, `i8`…`i64`, `usize`, `bool` | the integer of that width, `_Bool` |
| `f32` | `float` (soft-float ABIs: in an integer register) |
| `f64` (a host's 64-bit C ABIs) | `double` (docs/host.md §19.2) |
| a struct with layout `c` (§3), by value | the struct, by value as the ABI passes it |
| `&T`, `&mut T` (RAM) | `const T *`, `T *` |
| `?&T`, `?&mut T` | a pointer that may be null (`None` is null) |
| `*T`, `*mut T` | a raw pointer: `const T *`, `T *` |
| `&[T]`, `&mut [T]` as a parameter | two arguments, `const T *data, size_t len`, which the compiler builds |
| `fn(…) -> R` as a parameter | a function pointer: only a `#[c_callback]` fn, by name (§6) |
| `()` as a result | `void` |

Not crossing, each with its reason: an enum, `Option` other than `?&T`,
`Result`, a tuple, an array by value (it crosses behind a reference or
as a field), an array that carries its length (pass a slice), a slice as
a result or a field, a struct of another layout, a generic struct, an
affine struct (`an affine value cannot be handed to code that the
compiler does not check`), a `Pool`, `Str` (pass a slice of its bytes),
a varint, an integer of stated byte order, a fixed-point `q<I,F>`, a
unit quantity, `f64` on a part, a reference into another memory space (flash,
EEPROM: C sees one address space only in RAM), a relative link, a function pointer as a field or a
result, an async function type.

**Raw pointers** `*T` and `*mut T` exist for C: they may be written only
in an extern or `#[c_callback]` signature and in a field of a `c`-layout
struct (`a raw pointer (*u8) is C's: it is written in an extern "C" or
#[c_callback] signature and in a c-layout struct, nowhere else`). Mote
code can hold one (in a local, as an inferred type), pass it on, and ask
`p.is_null()`; it cannot dereference it, do arithmetic on it or make one
from an integer. A `*T` argument takes a `*T`, a `*mut T`, a `&T`, a
`&mut T` or a `?&T` of the same T (a `&flash T` too, read-only, on a
part whose flash is in the address space); a `*mut T` only what may be
written.
A type alias may name a raw pointer or a function type whose signature
has one (bindgen's `pub type VkInstance = *mut VkInstance_T` and `pub type
SDL_EventFilter = fn(*mut u8, *mut SDL_Event) -> bool`): the alias itself
is no place, and the rule applies where the alias is used, naming it
(`a raw pointer (*mut Handle_T, the type alias 'Handle') is C's: …`,
`test/types/ok_raw_ptr_alias.mt`, `err_raw_ptr_alias.mt`).
`mote size --unsafe` lists every pointer that crosses (§8).

## 3. `c` layout

`struct S c { … }` is laid out as the target's C compiler lays out the
same struct: each field at its C alignment, padding between, the size
rounded up to the struct's alignment. The alignments are the C parser's
ABI tables (`cabi_find`, src/cparse.h, docs/cparse.md §5): `"avr"` on a
2-byte-pointer target (avr-gcc: every alignment 1), `"arm"` on a part
with 4-byte pointers (the AAPCS: `u64` and `i64` 8-aligned, so is the
struct holding one). A raw pointer and a reference field are pointers;
`?&T` is too; a `bool` is `_Bool`; a fixed array is its element's
alignment. So a `c` struct and the C header's struct agree by
construction, and `mote check --layout` prints the offsets
(`test/types/ok_c_layout_arm.mt`, `ok_c_layout_avr.mt`); a field of
variable size is refused (`layout c allows fixed-size fields only`).
`mote check --layout` prints the program's own items, not the standard
library's.

On an RV32 part the C parser's `"rv32"` table is the psABI's (ILP32 and
ILP32E alike), and it agrees with `"arm"` on the alignment of every type
that crosses (it differs only in `long double`, which no Mote type is):
so `c_align` reads `"arm"` for every part with 4-byte pointers, which
`test/rv32/c_layout.mt` and `c_layout_e.mt` check against the numbers
clang and riscv64-elf-gcc give (docs/rv32.md §14).

## 4. Calls

A call of an extern function is an ordinary call in the IR: the
function is an `ir_func` with flag `IRF_EXTERN` and no blocks (the
verifier requires none), its parameters as declared (a function-pointer
parameter is a raw pointer, `*u8`, in the IR), its C symbol its decl's
name, and `c_stack` its `#[stack_bound]` (0: the default, §7). Constant
propagation assumes nothing of its result. The calling conventions were
chosen in Phases 1–3 so that this costs nothing: Mote's Thumb calls are
the AAPCS (docs/thumb.md §5: scalars, `u64` pairs at even registers, a
slice's two words, an aggregate's words by value, an aggregate result of
up to 4 bytes in r0 and a larger one through the address in r0), the
RV32 backend's the psABI's (ilp32, ilp32e: docs/rv32.md §5), the AVR's
avr-gcc's.

What differs is the stack's alignment: Mote keeps SP a multiple of 4,
the AAPCS wants 8 at a public interface. So each extern function the
program calls gets one small part in the image, its **call stub**
(`THF_CCALL`, docs/thumb.md §17), which Mote code calls as it calls any
function and which realigns SP, copies the stacked arguments below it,
calls the C function through its linked address and restores SP. An
argument slice of an extern call is built as for any call; a `*T`
argument from a reference is a `cast` of the same word (and so is a
reference that reaches a raw pointer any other way, an `if`'s arms
among them: `coerce` in `src/ir_lower.c`, `test/ir/raw_ptr_if.mt`); a
`#[c_callback]` fn passed for a `fn` parameter is a `fnaddr` (§6).

On RV32, Mote keeps sp as aligned as the psABI wants (16 bytes, 4 on
RV32E), so the call stub is a tail jump to the C function and nothing
else (docs/rv32.md §14).

### 4.1 `#[link_name("sym")]`

```
#[link_name("objc_msgSend")]
extern "C" {
    fn msg(obj: usize, sel: usize) -> usize
    fn msg_size(obj: usize, sel: usize) -> CGSize
}
```

An extern function is bound to the C symbol of its name, unless
`#[link_name("sym")]` on it (or on its block, for every function in it;
the function's own wins) names another: a C identifier in a string
(`#[link_name] takes the C symbol, a C identifier in a string:
#[link_name("objc_msgSend")]`; anywhere but on an extern function or
block: `#[link_name] belongs on an extern "C" function or block: it names
the C symbol the function is bound to`, both in `stack_bound_attr`'s
walk, `src/types.c`). So several Mote signatures can name one C function
that C programs call cast to each method's type: the Objective-C
runtime's `objc_msgSend` (std.gpu's Metal backend, docs/gpu.md §10.4).
The IR keeps the symbol on the function (`ir_func.csym`, `ir_csym()` in
`src/ir.h`); the AArch64 and x86-64 backends import it by that name, and
two functions bound to one symbol share its GOT slot (`a64_add_import`
is keyed by the name). On a part the link binds C by the function's own
name, so `#[link_name]` is refused there at the function (`#[link_name]
names the symbol a host's dynamic loader binds; a part's link binds C by
the function's own name`, `src/thumb.c`, `src/rv32.c`).
Tests: `test/types/ok_link_name.mt`, `err_link_name.mt`, the Metal
backend's calls (`test/hw/gpu`).

### 4.2 Structs of floats by value on AArch64 (HFAs)

AAPCS64 §6.8.2 passes a *homogeneous floating-point aggregate* — a
struct of 1 to 4 members, after flattening nested structs and fixed
arrays, that are all `f32` or all `f64` — in that many consecutive v
registers (`s` or `d`), and returns one in v0.., however large: CGSize
(two doubles) in d0, d1; MTLClearColor (four) in d0–d3 both ways. The
AArch64 backend does so for a call of a C function (`a64_hfa`,
`a64_compute_abi` in `src/a64.c`, the moves in `gen_call`,
`src/a64_sel.c`): the copy in the call's temporaries is loaded into
v(n).., a result stored from v0.. into the result's place. An HFA that no
longer fits in v0–v7 goes whole on the stack, and no later float takes a
register (rule C.3). Any other struct is as before: up to 16 bytes in x
registers, a larger one by reference to a copy, a larger result through
x8 (MTLSize, 24 bytes). Mote's own calls keep passing a struct in words:
the convention is C's only at the boundary. A `#[c_callback]` or exported
fn that C would call with an HFA by value is refused at the fn (`fn F is
called by C with a struct of floats (an HFA) by value, which the AArch64
backend passes only to C: take a reference`); the x86-64 backend's System
V classification of float structs is not done (task 69's scope).

Test: `test/hw/host/hfa` against `test/hw/host/hfa.c` (built as a dylib
by the system's compiler in `test/hw/host/run.sh`): HFAs of floats and
doubles both ways, 24 bytes by reference and returned through x8, 16 in x
registers, an HFA spilled, integers between; and the Metal backend's
messages with CGSize, MTLClearColor, MTLSize and NSRange (docs/gpu.md
§10.4).

## 5. The link of a program

`[c] archives` and `[c] objects` of mote.toml name the C code
(docs/link.md §8; each file hashed into mote.lock). `cabi_config` reads
`[c]` (archives, objects, `stack_bound`, `ram_sections`) into
`program.c` when the front end loads a project. `cabi_link(ir, arena,
isa, sub, &failed)` makes the link of a program: the files of `[c]` in
order, every `#[c_callback]` fn of the program provided by its name,
every extern function the IR keeps wanted (named in the unresolved
listing as `the Mote program (FILE:LINE)`), resolved. It returns NULL
when the program calls no C and names no C files.

`pass_reach` (docs/passes.md §2) runs it too, to a fixed point: a
callback that a linked object calls by name is an entry point, and
rooting it may reach more extern functions, which may pull in more
members. So a C object that calls `mote_report` keeps the
`#[c_callback] fn mote_report` in the image without any Mote code
naming it. The backend then calls `cabi_link` again for its image
(docs/link.md §7).

## 6. `#[c_callback]`

```
#[c_callback]
fn mix(acc: u32, b: u8) -> u32 { acc * 31 + b as u32 }

fold(&data, mix, 5)          // C calls mix through the pointer
```

A Mote fn may be handed to C only when marked `#[c_callback]`, which
gives it:

- **a stable address**: it is an entry point (`IRF_CCALLBACK`), never
  inlined away or removed, and `fnaddr @mix` gives its address as a raw
  pointer (bit 0 set on Thumb). This and a vector are the two places a
  real function pointer exists in a Mote image.
- **a C-compatible signature**: every type crosses (§2); a parameter may
  not be a function pointer (`which Mote cannot call`); it is not generic
  and not async (`C calls a function that returns when it is done`), so
  it cannot await; it has a body.
- **its name as a C symbol**: C may call it by name (`mote_report`,
  declared `extern` in the C source); two callbacks of one name are an
  error, and so is an object that also defines it (a weak definition in
  the object yields: a vendor's default hook is replaced).
- **a boundary for `return … from`** (docs/calls.md §5.2): a callback
  neither writes `return e from f` for another f nor calls a function
  that can return from beyond it (`'return ... from outer' cannot cross
  the #[c_callback] fn 'cb' (cb): C called it, and C's frames lie between
  it and any call of 'outer'`).
- **an entry in `mote size --unsafe`** (§8), with every site that passes
  it and every object that calls it by name.

An argument for a `fn` parameter of an extern function that is not a
`#[c_callback]` fn named directly is an error (`argument 'f' of each is
a function C will call: only a fn marked #[c_callback] can be passed,
by its name`), as is a trailing block.

A callback runs on the stack of the C code that calls it, inside the
extern call (§7), in the context of whatever called C: Mote's ISR and
executor rules apply to it as to the function that made the extern call.

## 7. Stack bounds

`mote stack` cannot see into C code, so a C call is assumed to use a
declared number of bytes: the function's `#[stack_bound(N)]` (on it, or
on its block), else `[c] stack_bound` of mote.toml (`stack_bound =
"2 KB"`, or a number of bytes), else 2 KB on a part and 64 KB on a host
(`CABI_STACK_PART`, `CABI_STACK_HOST`). On top of that bound, the C code
may call any `#[c_callback]` fn of the program: the call stub's depth is
its own frame + the bound + the deepest callback's depth, so `mote stack`
stays exact up to the declared bound (docs/stack.md §13):

```
stack of main: 1092 bytes
      0  __reset         no frame
     24  main            24 locals
     20  crc32           16 pushed, 4 locals
   1024  (C)             the C function's stack bound (#[stack_bound] or [c] stack_bound)
     12  mix             12 pushed
      4  __ovf_umul32    4 pushed
      8  __umull         8 pushed
```

A callback that calls an extern function that is not a leaf makes a
cycle (callback → C → any callback): every function of it needs
`#[recursive(max_depth = N)]`, and so does the extern declaration, whose
stub takes the bound (`max_depth_of` in `src/stack.c`); a declaration a
bindgen module makes cannot carry the attribute, so such a function is
declared in an `extern "C"` block of the program's own (docs/wifi.md
§6.2, the Wi-Fi supplicant's replies and keys).

`#[c_leaf]` on an extern function (or its block) says its C code calls
no `#[c_callback]` fn on the stack it is called on: its stub adds no
callback below the bound, so a callback that calls such a function is not
recursion. The blob OS layer's helpers are leaves (`esp_osi_thread`,
`esp_osi_heap_size`), and so are its two stack switches, whose callbacks
run on another stack (docs/blob_osi.md §4). The attribute anywhere else,
or with arguments, is an error (`test/types/ok_c_leaf.mt`,
`err_c_leaf_place.mt`); `test/blob_osi/size/stack.mt` is the golden of
its effect.

`mote timing` reports a C call as unbounded (`a C function at ADDR,
which the analysis cannot follow`): its cycles are not known.
`#[stack_bound]` anywhere but on an extern function or block is an
error.

## 8. `mote size --unsafe`

Every escape hatch of the program, in four sections:

```
extern "C": 2 declarations, 5 functions
  main.mt:13  extern "C" { 4 functions }
    crc32: fn(&[u8]) -> u32, 1 call, stack bound 1024 bytes
    …
callbacks: 2
  main.mt:24  mix: fn(u32, u8) -> u32
    passed to fold at main.mt:35
  main.mt:29  mote_report: fn(u32, u32) -> u32
    called by name from libfold.a(fold.o)
pointers that cross:
  main.mt:35  &[u8] into crc32 (data)
  …
  4 in all
linked C objects: 3, 338 bytes of flash, 4 of data, 4 of bss
  libcrc.a(crc32.o)                    48 flash      4 data      4 bss
  …
```

the extern declarations (blocks and single ones) with each function's
type, its calls in the source, `none kept` when the image keeps none,
and its stack bound; each callback with where it is passed and which
objects call it by name (`not in the image` when C is never given it);
each pointer that crosses, at its call site, into an extern function or
out of one, and from C into a callback's parameters or out of its
result; and the linked objects with their bytes (docs/link.md §8),
then the `[c] blob_heap` on a line of its own (docs/link.md §12).

## 9. Limits and what is not there yet

- **Parts.** The linker reads Thumb and RV32 objects. On an AVR part a
  program on the C boundary is refused at the first extern or callback
  function the program keeps (`'crc8' is on the C boundary, and the
  attiny85 links no C`), and so is `[c]` naming files. The RV32 backend
  links C through the same interface (docs/link.md §7, docs/rv32.md §14).
- **Cores.** Extern functions and callbacks are core 0's: a core block's
  program that reaches either is an error (`core 1's program reaches the
  C boundary at 'f'`), since one link serves one program.
- `CABI_MAX_STACK_ARGS` = 27 stacked argument words of one extern call
  (the Thumb stub's copy loop); 64 parameters; 256 callbacks of a
  program; `CFG_MAX_C_FILES` = 32 files and `CFG_MAX_C_RAM` = 8
  ram_sections patterns in `[c]`.
- An `extern "C" fn` with a body is an export: `pub extern "C" fn`, Mote
  code C calls by its name (docs/export.md §1); without `pub` it is an
  error. `mote build --lib` makes a C archive of a program's exports
  (docs/export.md §2).
- Variadic C functions are not declared: `mote bindgen` (task 54,
  docs/bindgen.md) lists them as unsupported. It writes a C enum as a
  Mote enum of its values and, where the enum type is used, the integer
  the ABI lays it out as (docs/bindgen.md §3.3), which is how this
  section's rule and the vendor's enum names meet.

## 10. Tests

- `test/types/ok_extern_c_types.mt`, `ok_c_callback.mt`,
  `ok_extern_c_block_attrs.mt`, `ok_c_layout_arm.mt`, `ok_c_layout_avr.mt`
  and the `err_extern_c_*`, `err_c_callback_*`, `err_raw_ptr_outside`,
  `err_stack_bound_place` cases: what crosses and each refusal.
- `test/ir/cabi.mt`: extern functions, `fnaddr` and `is_null` in the IR.
- `mote test test/link/rp2040` and `test/link/rp2350` (each file also a
  golden): the C `crc32` of the fixture archive `libcrc.a` (built once by
  `test/link/fixtures/build.sh` for each part's core, committed) gives
  0xCBF43926 for "123456789" in the simulator; `libfold.a` calls back
  into Mote through a pointer (`fold`) and by name (`report` →
  `mote_report`), passes `c` structs by value both ways (in r0, through
  the result address), `u64` arguments in registers and on the stack, and
  `?&T` as null and non-null.
- `test/link/size/`: `mote size --unsafe`, plain `mote size` with the
  linked objects' lines, and `mote stack` with `[c] stack_bound` and a
  callback on top of it.
- `test/link/needs/`: the unresolved listing through a program.
- `mote test test/link/rv32full`, `rv32noa` and `rv32e`: the same two
  files on the RV32 test parts, with the fixtures built for rv32imac,
  rv32imc and rv32ec (ILP32E); `test/link/rv32size/`: `size --unsafe`,
  plain `size`, `build --map`, `stack` and the profile on rv32full
  (docs/rv32.md §14).
- `test/link/err_avr.mt`: the refusal on an AVR part.
