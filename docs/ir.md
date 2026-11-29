# IR — the specification of `src/ir.c` and `src/ir_lower.c`

This file is the spec of the intermediate representation (Phase 1, task
11): the instruction set, how the typed AST is lowered to it, the dump
that `gyr ir` prints, and the verifier's rules. The code follows this
file; when they disagree, the code is wrong or this file is changed first,
in the same commit.

The IR sits between the front end (`gyr check`: resolver, types, roots,
comptime, manifest) and the whole-program passes (task 12, docs/passes.md),
async lowering (task 13, docs/async.md) and the AVR backend (task 15). Lowering runs only on a program
the front end accepted, and reads only what the front end left on the
tree: `node->ty`, `decl->ty`, `node->val`/`decl->val` (comptime values),
`decl->reg` and the register addresses, `p->manifest`.

## 1. Shape

A **program** (`struct ir_program`) is a list of functions and a list of
statics.

A **function** (`struct ir_func`) is one monomorphised Gyr function: a
name, its Gyr result type, its parameters, a table of virtual registers,
a table of stack slots, and a list of basic blocks. Block 0 is the entry.

- **Registers** `%N` hold scalars. Each register has exactly one Gyr type
  for its whole life, set when it is created. The IR is **not SSA**: a
  register may be written by several instructions (`copy` writes it), and
  a loop updates the same register on every iteration, so there are no
  phis. The backend's allocator computes liveness.
- **Slots** `$N` are stack memory for aggregates and for scalars whose
  address is taken. A slot has a Gyr type; `addr $N` gives its address.
- A **block** `bbN` is a list of instructions that ends in exactly one
  terminator and has none before it.

**Scalars** are the values that live in registers (a `simd<T, N>` or
`mask<T, N>` too, docs/simd.md §4.1): integers (exact width,
including the byte-order types such as `u16be`), `bool`, unit quantities
(`Duration`, `Frequency`, `Voltage`, `Cycles`, as unsigned integers of
8 bytes of ns, 4 of Hz, 2 of mV and 4 of cycles), references (a slice `&[T]` is a reference: pointer and
length, one register), and, before task 13, futures and handles (after
it, a handle is the `u8` index of a task slot and no future remains; in
memory, as the `Ok` of a spawn's `Result`, a handle is that one byte
already). A
`bits(uN) {…}` value is its `uN`: the IR type of a bit-field value is its
base integer. Unit and `never` have no value and no register.

**Aggregates** are everything else: structs, tuples, arrays, enums,
`Option`, `Result`, `Atomic<T>`, `Str`, `Busy<f>` (the error of a
`spawn`'s `Result`: a tuple of `f`'s parameter types whose fields are
named after the parameters, printed `Busy<f>`; types.h), and the state
structs of async
lowering (tuples with a name and explicit field offsets, `blink.state`,
whose fields may share bytes; printed by their name; docs/async.md §2). They live in memory (slots, statics, or memory a
reference points at) and are handled by address.

An immediate of a big-endian type (`u16be` …) holds what the type's
registers hold, the value's bytes in memory order: lowering reverses the
bytes when it folds a constant into one (`0xcafe as u16be`, a literal
given that type, a constant of it), as the `cast` it replaces would. A
`varint` is a 32-bit unsigned scalar, a `q<I,F>` the signed integer of
its raw bits (docs/bytes.md §3, §4).

Every value carries its Gyr type, and no instruction converts implicitly:
an 8-bit `add` takes two `u8` and gives a `u8`. There is no integer
promotion anywhere in the IR; widening is an explicit `cast`.

### Memory spaces

Every instruction that touches memory names its space:

| space | what it is | written in the dump |
|---|---|---|
| ram | SRAM: slots, `static`s without `in`, `static … in ram` | `.ram` |
| flash | program memory: `const`s, `static … in flash`, string literals | `.flash` |
| eeprom | `static … in eeprom` | `.eeprom` |
| mapped | `in mapped` memory | `.mapped` |
| io | hardware registers (`reg` declarations), by data-space address | `.io` |

A reference type names its space (`&flash [u8]`). Inside the IR every
reference register has a concrete space: a parameter written `&T` (no
space) is space-generic in Gyr, and lowering instantiates the function
per space of its arguments (§5), so a load through it is `load.flash` in
one instance and `load.ram` in the other. A reference with no space that
is read out of memory (a struct field of type `&T`, a slot holding a
reference) is a ram reference; storing a non-ram reference into such a
location is reported (§8), so a ram load is never emitted for flash.

## 2. Instructions

Operands are registers (`%3`) or immediates (`5`, `true`). An immediate
takes the type of the operation it appears in. The table gives each
opcode, its dump form, and what the verifier requires (§6).

### Values and arithmetic

| opcode | dump | meaning |
|---|---|---|
| `copy` | `%d: T = copy x` | `%d ← x`; the only way to write a register a second time |
| `add` `sub` `mul` | `%d: T = add a, b` | two's-complement, wrapping, in exactly `T` (an integer, or a unit quantity for `add`/`sub`) |
| `div` `rem` | `%d: T = div a, b` | signed or unsigned by `T`; a zero divisor is excluded by a `check_div` before it |
| `and` `or` `xor` | `%d: T = and a, b` | bitwise, `T` an integer |
| `shl` `shr` | `%d: T = shl a, n` | `n` is any integer type; `shr` is arithmetic for signed `T` |
| `neg` | `%d: T = neg a` | two's-complement negation |
| `not` | `%d: T = not a` | bitwise for integers, logical for `bool` |
| `eq` `ne` `lt` `le` `gt` `ge` | `%d: bool = lt a, b` | operands of one type; ordering is signed or unsigned by that type |
| `cast` | `%d: U = cast a` | integer to integer (truncates, zero- or sign-extends, swaps byte order), `bool` to integer, a unit quantity to its representation (§4); a pool link to the integer of its width and back; and between addresses: a reference (not a slice) to a reference of the same space (the same address viewed as another type's: a byte image, docs/bytes.md §2), a reference to `usize` and back (relative links, docs/bytes.md §5) |
| `ovf_add` `ovf_sub` `ovf_mul` | `%d: bool = ovf_add a, b` | true when `a op b` does not fit the operands' type (for `+?` and friends) |

### 2.4 Exclusive loads and stores (ARMv8-M Main)

On a part whose `DEVICE.arch` is `ArmV8mMain` an `Atomic<T>`'s `add`,
`sub`, `or`, `and` and `swap` of a `T` of 1, 2 or 4 bytes lower to a retry
loop of two intrinsics instead of `atomic_add`/`atomic_sub`/`atomic_or`/
`atomic_and`/`atomic_swap` (which the backend would make a PRIMASK
critical section):

```
  br again
again:
  %old: T = intrinsic ldrex(%p)           ; the exclusive load (LDREX[B|H])
  %new: T = add %old, v                   ; sub, or, and; for swap, v itself
  %st: u32 = intrinsic strex(%p, %new)    ; the exclusive store: 0 when it stored
  %c: bool = ne %st, 0
  cbr %c, again, done
done:                                     ; swap's value is %old
```

The verifier requires `ldrex`'s operand to be a reference to an
`Atomic<T>` and its result a `T`; `strex`'s operands that reference and a
`T`, its result `u32`. An exception between the two clears the core's
monitor (docs/sim_cm.md §3.1), so the store fails and the loop reads
again: no update is lost to an interrupt that changes the same static.
`load` and `store` stay `atomic_load`/`atomic_store` (one instruction of
at most a word), and an 8-byte `Atomic` or a `Critical` keeps the
critical section, as do the full executor's `wake_bits` and `take_ready`,
which async lowering makes after this lowering (docs/exec.md §14.2).
`test/ir/exclusive.gyr` shows the loops, `test/thumb/v8m/or_and.gyr` runs
`or` and `and` against an interrupt.

### 2.6 f32 (a part with `CAPS.fpu32`)

On a part whose `CAPS.fpu32` is true (the RP2350) an `f32` is a scalar
of the IR: a register holds it, a slot or a static stores its 4 bytes,
and an immediate of type f32 is its IEEE single-precision bit pattern
(the dump prints the number: `%4: f32 = add %3, 1.5`; a call's argument
and a static's initial value print the bits). Lowering makes:

- a decimal literal whose type is f32 the nearest f32 (`strtof` of its
  digits); an integer literal where an f32 is expected that integer's
  nearest f32;
- `+`, `-`, `*`, `/` on f32 `add`, `sub`, `mul`, `div` with no check (IEEE
  arithmetic, round to nearest even: an overflow is infinity, 0/0 NaN);
  `-x` `neg` (the sign bit; of a constant, at once); the other operators
  are refused;
- a comparison of two f32 `eq` … `ge` (false when either is NaN, but `ne`);
  of two constants, at once, by the host's IEEE compare;
- `x as f32` from an integer of at most 32 bits (or a literal) and
  `x as I` from an f32 to such an integer `cast` (toward zero, saturating
  at `I`'s bounds, NaN 0); of a constant, at once. A 64-bit, fixed-point,
  byte-order or varint integer is refused.

The checker allows `as` between f32 and an integer, and gives `-` its
expected type. The passes do not fold f32 (`opt.c`'s constants and
ranges are for integer types only), and a part without `fpu32` refuses
the type wherever it appears (§8). The Thumb backend's code is
docs/thumb.md §6.11.

**Equality of aggregates.** `==`/`!=` on a fieldless enum compares the
two tags (`get_tag`, `eq`). On an enum with payloads, an `Option`, a
`Result` or a tuple there is no single instruction: lowering compares
structurally, in branches, and writes the `bool` in a join block
(doc.pdf compares `power.wake_cause() == Some(Cause.Watchdog)`). For
two values at `pa` and `pb`: the tags first (`get_tag` of both, `eq`;
different variants are unequal), then, for the variant they share, its
payload fields in order through `payload`; a variant without a payload
(or whose payload is `()`) is equal by its tag alone. A payload field is
compared the same way: a scalar by `load` and `eq`; a struct or tuple
field by field (`field`); a nested enum, `Option` or `Result` by its tag
and its payload. The first difference branches to the "unequal" block.
`test/avr/eq_enum.gyr` runs every shape on the simulator.

### Memory

| opcode | dump | meaning |
|---|---|---|
| `addr` | `%d: &mut ram T = addr $s` | address of slot `$s` |
| `global` | `%d: &S T = global @name` | address of a static |
| `field` | `%d: &S F = field p, k` | address of field `k` of the struct or tuple `p` points at |
| `elem` | `%d: &S T = elem p, i` | address of element `i` (`usize`) of the array or slice `p` points at; bounds are checked before, by `check_lt` |
| `payload` | `%d: &S F = payload p, V.k` | address of payload field `k` of variant `V` of the enum, `Option` or `Result` at `p` |
| `load` | `%d: T = load.S p` | reads a scalar `T` through `p: &S T`; with an immediate address, reads a hardware register (`load.io PORTB@0x38`) |
| `store` | `store.S p, v` | writes a scalar; `p` may be an immediate register address in `io` |
| `memcpy` | `memcpy.S dst, src : T` | copies a whole aggregate `T` from `src` (space `S`) to `dst` (ram, or mapped: a host view's writable memory, std.gpu's buffers) |
| `fill` | `fill dst, v : [T; N]` | writes `v` into every element of a fixed array (`[v; N]`) |
| `len` | `%d: usize = len p` | the length of the slice `p`, or of the `[T; ..N]` `p` points at (its prefix) |
| `set_len` | `set_len p, n` | sets the length of the `[T; ..N]` at `p` (`push`, `pop`, `clear`, literals) |
| `mkslice` | `%d: &S [T] = mkslice p, lo, hi` | the slice of elements `lo..hi` of the array or slice at `p`; bounds are checked before |
| `get_tag` | `%d: uN = get_tag.S p` | the stored tag of the enum, `Option` or `Result` at `p` (enums: the variant's declared value; `Option`: 0 `None`, 1 `Some`; `Result`: 0 `Ok`, 1 `Err`) |
| `set_tag` | `set_tag p, k` | stores tag `k` at `p` (ram) |
| `next_variant` | `%d: &S E.. = next_variant.S p` | the address of the element after the one at `p: &S E..` in a sequential array: `p` plus the size of the variant whose tag is at `p`; `%d` has `p`'s type (Phase 2 task 31, docs/enums.md §8). The backends see it rewritten (`ir_select_variants`): the tag, the size from the enum's flash table `@E..sizes`, an `add` |

Layouts (field offsets, tag size, payload offset, the `[T; ..N]` prefix,
the null niche of `Option<&T>`) are not spelt out in the IR: the backend
takes them from `type_layout`, `type_fields` and `type_variant`, which the
type checker already computed. The IR names fields and variants.

### Calls

Every call carries its **destination**. A call whose result is a scalar
writes a register (`-> %d`); a call whose result is an aggregate writes
its result **in place** into memory the caller names (`-> [%p]`, the
callee's hidden first parameter `sret`); a call returning unit or `never`
has none. In-place construction is an IR rule, not an optimisation:
`let p = make()` passes the address of `p`'s own slot, `return make()`
passes the function's own `sret`, a struct literal's field initialised by
a call passes the field's address, and an array returned from a call
writes its elements straight into the destination. Only an assignment to
a place that the call's arguments also mention goes through a temporary.

| opcode | dump | meaning |
|---|---|---|
| `call` | `%d: T = call @f(a, b)` / `call @f(a) -> [%p]` | direct call of an IR function |
| `fnaddr` | `%d: *u8 = fnaddr @f` | the address of a `#[c_callback]` fn, as a raw pointer, for C to call (docs/cabi.md §6); the verifier requires the callee to be one |
| `intrinsic` | `%d: T = intrinsic NAME(a, …)` | a built-in the backend expands (§4) |

Arguments: a scalar parameter takes a register or immediate of exactly its
type; an aggregate parameter is passed **by address** (`&mut ram T`) of a
copy the caller owns (`byval` in the function header), so a callee may
write its `var` parameter without touching the caller's variable. Both
aggregate rules are the IR's, not a machine convention: the AVR backend
passes aggregates by value and returns those of up to 8 bytes in
registers, as avr-gcc does, and turns the addresses into that on its own
copy of each function (docs/avr.md §5).

An **extern "C" function** (docs/cabi.md §4) is an IR function with flag
`extern` (`IRF_EXTERN`) and no blocks: a signature, called with `call`
like any other; the verifier requires that it have no blocks. Its
`fn(…)` parameters are raw pointers (`*u8`), which `fnaddr` gives; a
`*T` argument from a reference is a `cast` of the same word (the cast
rule of §2 allows a reference, a pointer or a `usize` to become a
pointer, and a pointer a `usize`). A `#[c_callback]` fn has the flag
`c_callback` (`IRF_CCALLBACK`), printed after its signature.

### `return … from`

`return e from f` (Phase 2 task 32) has no opcode of its own: it lowers
to the shape `?` produces, so the two share every pass and backend. The
front end leaves the chains on `p->rfrom` (docs/calls.md §5.3): each
member of f's chain with the payload P the chain carries, and f with P
and whether it wraps (P is E of f's `Result<T, E>`, and f's result is
`Err(P)`).

- **A member's IR result is `Result<T, P>`**, T its own result type
  (`()` for a unit member, and for a `-> never` member, which only ever
  returns Err), so its signature in the dump says so: `fn byte(… ) ->
  Result<u8, E>`. The source signature does not change. Its frame lowers
  the body against T as if T were the result: a scalar T is stored in the
  Ok payload where it returns, an aggregate T is built in place in the
  Ok payload (its address is the frame's destination), and every plain
  return (an explicit `return`, the body's value, a `?` of its own
  Result) sets the tag Ok before `ret` — the stores `return Ok(v)` makes.
  An async fn, or one with `fn` parameters (expanded inline, §5), is
  never a member: the first is refused by docs/calls.md §5.2, the second
  unwinds with the frame it is expanded in.
- **A call of a member** writes its `Result<T, P>` into a temporary
  (`call @byte(…) -> [%t]`) and checks the tag, exactly as `byte(…)?`
  does: Ok gives the payload as the call's T (nothing for `()`, `trap
  unreachable` after a `-> never` member), Err **unwinds** (below).
- **`return e from f`** in a member: `e` goes into the Err payload of
  the member's own result (into `Err(e)` inside it when P is f's whole
  result and the return gave an E), the tag is set Err, `ret`.
- **Unwinding** from frame F (a member's Err at a call, or the return
  itself) goes to the nearest frame that is f, looking from F through
  the inline expansions it is in up to the IR function; a trailing block
  belongs to the frame it is written in (§4). In f (an IR function or an
  expansion of a function with `fn` parameters), the payload is f's
  result: `Err(payload)` built in f's destination when f wraps, else
  the payload copied there, or loaded and returned in a register for a
  scalar result, or nothing for `()`; then f's own exit (`ret`, or the
  branch out of an expansion). In a member, the payload is copied into
  the member's Err payload, the tag set Err, `ret`. Nothing else runs on
  the way: Gyr has no destructors, an expansion's exit is a branch, and
  the affine values the front end refused to leave owned are all there
  is (docs/calls.md §5.2).

So the frames between f and the return each carry a tag byte in their
result and test it after each call, which is what `?` costs; `gyr
size` on `test/return_from/parse.gyr` and `parse_try.gyr` (the same parser
with `?`) gives the same image (733 bytes on the ATtiny85;
`test/return_from/size.sh` asserts they are within 8 bytes).
`test/ir/data_stacks.gyr` shows the lowering of data stacks (§4).
`test/ir/return_from.gyr` shows `load` and `load_try` lowered to the same
instructions; `return_from_frames.gyr` the unit, never and Result
members, a payload that is f's whole Result, f that is no Result (its
payload returned in a register), a trailing block returning from the
function it is written in, and f expanded inline.
`test/return_from/frames.gyr` runs every frame shape in the simulator,
`async.gyr` an async f.

### Checks and traps

A check is one instruction that traps when its condition fails. It keeps
the span of the expression that needs it, so task 12 can delete the ones it
proves unnecessary and report the ones that remain (`gyr size --checks`),
and the backend turns each remaining one into a conditional branch to the
shared trap label.

| opcode | dump | traps when |
|---|---|---|
| `check_add` `check_sub` `check_mul` | `check_add a, b : T @L:C` | `a op b` does not fit `T` |
| `check_div` | `check_div a, b : T @L:C` | `b` is 0, or `T` is signed and `a / b` is `MIN / -1` |
| `check_neg` | `check_neg a : T @L:C` | `T` is signed and `a` is `MIN` |
| `check_shift` | `check_shift n : T @L:C` | the shift amount `n` is not below the width of `T` |
| `check_lt` | `check_lt i, n @L:C` | not `i < n` (`usize`): an index against a length |
| `check_le` | `check_le a, b @L:C` | not `a <= b` (`usize`): slice bounds |
| `trap` | `trap REASON @L:C` | always (a terminator) |

Trap reasons (`enum ir_trap`): `overflow`, `div_zero`, `shift`, `bounds`,
`unreachable`, from async lowering `cancelled` (an `await` of a
handle whose task was cancelled; docs/async.md §6), and `unwrap` (the
`None`/`Err` arm of `.unwrap()` and `.expect(msg)`, docs/bytes.md §2), and
`assert` (the false arm of `assert(c)`, docs/tools.md §2.3; the backend
gives it unreachable's code in the reserved word, docs/avr.md §7), and
`stale` (a dereference through a link of a `Pool(T, N, gen)` whose
generation is not its slot's, or by number of a free slot, and a free
through such a link: `eq` of the two generation bytes, `cbr`, `trap
stale`, docs/bytes.md §5.2; it shares unwrap's code), and `stack` (a
push or a declaration past its data stack's limit, or past the array's
`max =`: a `check_le` or `check_lt` with this reason, docs/stacks.md §7;
it shares bounds' code). A `spawn` that finds
no free slot does not trap: it returns `Err(Busy)`. Checks carry the reason they trap with: `overflow` for
add/sub/mul/neg, `div_zero` for div (whose signed `MIN / -1` case is an
overflow, reported under the same check), `shift`, `bounds` for
`check_lt`/`check_le`. `trap unreachable` ends the block after a call of a
`-> never` function.

Which operations get a check:

- `+ - *` (and `+= -= *=`) on integers: `check_add`/`check_sub`/
  `check_mul`, then the wrapping op. `+% -% *%` get none. `+? -? *?` get
  none: they branch on `ovf_*` and build `Some`/`None`.
- `/ %`: `check_div`. Unary `-` on a signed integer: `check_neg`.
- `<< >>` with an amount that is not an immediate below the width:
  `check_shift`.
- indexing `a[i]`: `check_lt i, len`; slicing `a[lo..hi]`: `check_le lo,
  hi` and `check_le hi, len` (a missing bound is 0 or the length).
- `as` never traps: narrowing truncates (the concept documents it), and
  `.try_into()` gives an `Option`.
- `push` on a full `[T; ..N]` does not trap: it returns `None`.
- A `for` loop's own indexing gets no check: the loop compares the index
  with the length before every element.

Unit-quantity `+`/`-` (Duration, …) are checked like integers of their
representation.

An operation that cannot trap gets no check: `/` and `%` by a non-zero
immediate (not `-1` for a signed type), a shift by an immediate below the
width, an index that is an immediate below a fixed length, and an
operation on two immediates, which lowering folds to its value when the
value fits (otherwise the check stays, with immediate operands). Every
other check is left for task 12 to prove away.

### Registers (hardware)

| opcode | dump | meaning |
|---|---|---|
| `load.io` | `%d: u8 = load.io PORTB@0x38` | read a whole register |
| `store.io` | `store.io PORTB@0x38, v` | write a whole register |
| `field_rmw` | `field_rmw.io PORTB@0x38, v, mask 0x01, shift 0, width 1, keep 0x3e` | write field bits `mask` (`width` bits at `shift`) with `v`, keeping the register bits in `keep` |

A register's address comes from its declaration (`reg NAME @addr`), as
the comptime interpreter evaluated it; with a device, it is the address
`p->manifest` lists. Field reads are explicit: `load.io`, `shr`, `and`.

`field_rmw` is the instruction for `R.f = v`. `keep` is the set of the
register's other bits that are `rw`: the backend reads the register, keeps
`keep`, merges `(v << shift) & mask` and writes. Every bit not in `keep`
and not in `mask` is written as 0, so a `w1c` flag or a `w1t` toggle is
never written back with the value read (docs/manifest.md §8). When `keep`
is 0 the write needs no read: `TIFR.tov0 = 1` is a plain write of
`0x02`. Whether a one-bit `field_rmw` becomes `sbi`/`cbi` is the
backend's decision from the manifest (`struct mf_reg.bit`); the IR only
carries the address. A compound assignment to a field (`PORTB.pb1 ^= 1`)
is a field read, the operation, and a `field_rmw`; to a whole register
(`PORTB |= 0x04`) a `load.io`, the operation and a `store.io`. The type
checker has already refused these on `w1c`/`w1t` bits.

### Interrupts

| opcode | dump | meaning |
|---|---|---|
| `isr_enter` | `isr_enter` | first instruction of an `#[isr]` function |
| `isr_exit` | `isr_exit` | the terminator that leaves an `#[isr]` function (`reti`); `ret` is not used in one |

### Async (pre-lowering form, removed by task 13)

Async functions are lowered like any other function, with their flag set,
and these instructions mark what task 13 (docs/async.md) turns into state
machines. None of them survives task 13 (§6, rule 5); the backend never
sees them.

| opcode | dump | meaning |
|---|---|---|
| `future` | `%f: Future<T> = future @f(a, …)` | calling an `async fn`: makes its future (its state, once task 13 sizes it) without running it |
| `await_point` | `await_point #k %f -> bbN` | **terminator**: suspend until `%f` (a future or handle) is ready, then continue at `bbN`. `k` numbers the await points of a function from 0. With several operands, `await_point #k %f, %g -> bbN`, it waits for all of them: exec.full's `join` (docs/exec.md §14.8, docs/async.md §8) |
| `await_take` | `%v: T = await_take %f` / `await_take %f -> [%p]` | the result of a ready future or handle |
| `select` | `select %f0 -> bbA, %f1 -> bbB` | **terminator**: suspend until one of the futures is ready, continue at its block |
| `spawn` | `spawn @f(a, …) site N -> [%r]` / `%h: Handle<T> = spawn @f(a, …) site N wait` | start a task; `N` numbers spawn sites in the program. The plain form writes the spawn's `Result<Handle<T>, Busy<f>>` in place at `%r` (the aggregate rule, like an `sret` call): task 13 fills it, `Ok` with the handle or `Err` with the arguments (docs/async.md §6). `wait` is `await spawn`: it waits for a free slot, never fails, and gives the handle |
| `cancel` | `cancel %h` | cancel a task (`h.cancel()`) or drop a future (the arm of a `select` that lost) |
| `intrinsic wait` | `%f: Future<()> = intrinsic wait(p)` | the future of `flag.wait()` on the `Atomic<bool>` at `p`: ready when the flag is true, which it then clears (docs/async.md §9) |
| `intrinsic pending` | `%f: Future<()> = intrinsic pending()` | the future of `exec.event.pending()`: pending at its first poll, ready at the next (docs/async.md §9) |
| `intrinsic slots` | `%n: u8 = intrinsic slots()` | the number of task slots (`exec.micro.slots()`); async lowering makes it an immediate |
| `intrinsic poll` | `%r: bool = intrinsic poll(j)` | the poll of task slot `j` (`exec.micro.poll(j)`); async lowering makes it a call of that slot's poll function (docs/async.md §13) |

`await e` lowers to the operand's future, `await_point`, and in the
resume block `await_take`. `select` evaluates each arm's future, then
`select`; each arm's block starts with `await_take` of its own future and
`cancel` of every other arm's future (not of a handle), then binds the
arm's pattern. `.block()` outside async code is the intrinsic `block`;
the intrinsics `block`, `wait`, `pending`, `slots` and `poll` are async
instructions too, for rule 5.

What task 13 relies on: every local of an async function is a register or
a slot with its Gyr type (registers are named after their local in the
header, §7), so the set live across an `await_point` is computable, and
`type_is_affine()` on a local's type says whether cancel glue must close
it.

### Terminators

| opcode | dump |
|---|---|
| `br` | `br bbN` |
| `cbr` | `cbr c, bbT, bbF` (`c: bool`) |
| `ret` | `ret` / `ret v` |
| `trap` | `trap REASON` |
| `isr_exit` | `isr_exit` |
| `await_point` | `await_point #k f -> bbN` |
| `select` | `select f0 -> bbA, f1 -> bbB, …` |

## 3. Statics and constants

Each `static` is an IR static (`@name`, module-qualified outside the root
module) with its type, space, mutability and its initial value as a
comptime value (`struct cval`, printed as Gyr source). The initial value
of a static is folded here, not by the comptime interpreter (which leaves
statics alone, docs/comptime.md): literals, constants (their comptime
value), `comptime e`, arrays, `[v; N]`, struct and tuple literals,
variants, `Some`/`None`/`Ok`/`Err`, `Atomic.new(v)`, strings, and
`undefined` (no value: the static is zero-filled). Anything else is
reported (§8).

A `const` is never re-evaluated: a scalar constant becomes an immediate
where it is used; an aggregate one (an array, a struct) becomes a flash
static named after the constant, emitted once on first use. A string
literal becomes an anonymous flash static `@str.N`. A `comptime e` in a
body uses `node->val` the same way (an aggregate one is `@comptime.N`).

## 4. Built-ins

What the type checker accepts on built-in types lowers as follows.

| construct | lowers to |
|---|---|
| `a.len()`, `a.len`, `a.is_empty()` | `len` (an immediate for `[T; N]`) |
| `a.push(v)` on `[T; ..N]` | `len`, compare with `N`, `elem`, store, `set_len`; the `Option<()>` result |
| `a.pop()`, `a.clear()` | `len`, `set_len`, the element into an `Option` |
| a sequential array (`[E..; ..N]`, `[E..; >..]`, `&[E..]`, Phase 2 task 31) | its own type, laid out as `[u8; ..N]` (the length counts bytes); a byte offset through its bytes view (`cast` to `[u8; ..N]`); `push` writes the variant at the length (`elem` of the view, `cast` to `&ram E..`, `set_tag`, `payload` stores) and adds its size, or tests the tag of a value it did not write out; `for` walks from `elem p, 0` with `next_variant` to the byte length; a payload name in `match` is its `payload` address. docs/enums.md §8 |
| a growing array (`[T; >..]`, `[T; >..<]`, Phase 2 task 30) | the `[T; ..65535]` it is laid out as, on a data stack: its declaration loads its stack's top (`@ds.top<k>`, a u16 offset into `@ds.region`), stores the top past its length, `elem` of the region `cast` to the view, `set_len 0`; `push` is `len`, the `max =` compare (`check_lt … stack`), `elem`, the new top (`cast` to `usize`, `sub`, `add`), the limit compare of a checked stack (`check_le … stack`), the top stored, the element built in place, `set_len`; `extend(s)` on a host one compare and the top stored, then the bytes copied upward by integer loads and stores through `cast` addresses, then `set_len`, on a part a loop of pushes (docs/stacks.md §8.1); `pop` and `clear` as on `[T; ..N]`; every exit of a scope stores its mark back; a function that pushes through a parameter has one instance per stack (`f{ds0}`, `f{ds1 max 4}`). docs/stacks.md §7 |
| `o.is_some()`, `is_none`, `r.is_ok()`, `is_err` | `get_tag`, `eq` |
| `o.unwrap_or(v)`, `r.unwrap_or(v)`, `o.ok_or(e)`, `r.ok()`, `r.err()` | `get_tag` and a branch |
| `x.try_into()` | `intrinsic fits.U(x)`, a branch, `cast` into `Some` |
| `r.or_else { e => body }` | `get_tag` and a branch: `Some` of the `Ok` payload, or `e` bound to a copy of the `Err` payload, the block, and `None`; nothing is built when the value is dropped |
| `b.name` on a `Busy<f>` | `field` of the parameter's index |
| `500.ms()`, `3.3.v()`, … on literals | an immediate in the unit's base (ns, Hz, mV, cycles) |
| `x.ms()`, … on an integer value | `intrinsic unit.ms(x)` |
| `Atomic.new(v)`, `Critical.new(v)` in a static's initialiser | the inner value (an `Atomic<T>` or a `Critical<T>` has `T`'s layout) |
| `a.load()`, `store`, `add`, `sub` on `Atomic<T>` | `intrinsic atomic_load(p)`, `atomic_store(p, v)`, `atomic_add`, `atomic_sub`; on ARMv8-M Main `add`, `sub` and `swap` of 1, 2 or 4 bytes are the exclusive loop of §2.4 |
| `c.get()`, `c.set(v)` on `Critical<T>` | `intrinsic atomic_load(p)`, `atomic_store(p, v)` (docs/exec.md §12) |
| `o.unwrap()`, `r.expect("why")` | `get_tag`, a branch, and `trap unwrap` on `None`/`Err`; the message is dropped |
| `assert(c)` (the built-in, docs/tools.md §2.3) | `cbr c`, and `trap assert @L:C` (the call's place) on the false arm |
| `cpu.sev()`, `cpu.wfe()`, `cpu.fence()` (hal.cpu, docs/cores.md §5) | `intrinsic sev()`, `wfe()`, `fence()`: nothing in, nothing out; `sev`, `wfe`, `dmb sy` on Thumb, nothing on AVR |
| `sync.word_sized<T>()`, `exec.event.executor()` | a constant at lowering, folded in an `if` like `exec_full()` (docs/cores.md §4, docs/exec.md §15.10) |
| `hal.cpu.core_number()` | the program's core, an immediate at lowering; `core_number() == K` and `!= K` folded in an `if` like `exec_full()` (docs/cores.md §2) |
| `sync.word(v)`, `sync.of_word<T>(w)` | a `cast` between an integer of at most 4 bytes and `u32` |
| `a.as_str()`, a string as `Str` | `mkslice`, then `intrinsic as_str(s)` |
| `f.block()` | `intrinsic block(f)` |
| `d.spin()` on a `Duration` | `intrinsic spin(d)`: busy-waits `d`; the backend makes it a counted loop whose count comes from the clock when `d` is an immediate (docs/avr.md §6.8) |
| `flag.wait()` on `Atomic<bool>` | `intrinsic wait(p)`, a `Future<()>` |
| `a.swap(v)` on `Atomic<T>` | `intrinsic atomic_swap(p, v)`: the old value; `v` stored in the same step |
| `a.or(v)`, `a.and(v)` on `Atomic<T>` | `intrinsic atomic_or(p, v)`, `atomic_and(p, v)` (docs/exec.md §12, §14.2) |
| the full executor's built-ins | `wake_bits(m)` (a `u32`), `take_ready()` (a `u32`), `tq_when(i)` (`u32`), `tq_set_when(i, at)`, `tq_who(i)` (`u8`), `tq_set_who(i, w)`, which async lowering expands (docs/exec.md §14.2; after it none is left, rule 5), and hal.cpu's `mask()` (`u8`) and `unmask(s)`, which the backends expand (`test/ir/exec_full.gyr`) |
| `a / b` of two quantities of one unit | `cast` of each to the unit's representation (`u64` for `Duration`, `u32` for `Frequency` and `Cycles`, `u16` for `Voltage`), `check_div` and `div` (two immediates fold); a cast may take a unit quantity for this |
| a call of an `#[intrinsic] fn NAME` of the standard library | `intrinsic NAME(args)`, the arguments as scalar operands, a `Future` for an async one: `pending`, `slots`, `poll`, `cli`, `sei`, `cpu_sleep` (an immediate bool: `sei` first), `boot` (the boot record, `u16`) (docs/exec.md §2), `uart_tx(mask, byte, baud)` (hal.uart's transmitter: two `u8` operands and an immediate baud, nothing given; docs/fmt.md §2, docs/avr.md §6.9), `restart()` (hal.cpu's reset: the watchdog, or a jump into a micronucleus bootloader; nothing taken or given; docs/hw.md §5, `test/ir/restart.gyr`), `test_case()` (the selected test, `u8`) and `test_verdict(v)` (a `u8`, nothing given): std.test's, which reach gyr test's test block (docs/tools.md §2.2, `test/ir/test_harness.gyr`); the backend refuses them in an image gyr test did not build; `run_code(state, routine)` (the cpu engine's: two references, its routine's status, a `u8`; a call of the code at the routine, docs/program.md §17.4, docs/avr.md §6.10, docs/thumb.md §6.12, `test/ir/run_code.gyr`); `rom_u16(addr)` (hal.cpu's: a `u32` address, the `u16` there, which the program does not own) and `rom_call(f, a0, a1, a2, a3)` (five `u32`s, the `u32` the function gives: a call of the boot ROM's code at `f`), the manifest's `rom_bootsel` made of them (docs/thumb.md §6.14, docs/manifest.md §20.3, `test/ir/rom_call.gyr`; the AVR backend refuses both, `test/avr/err_rom_call.gyr`); and `core_load.NAME(image)` (not a function of the library: the lowering of `core.NAME.start()` emits it before the call of the manifest's `core_start`, with a reference to the flash constant `@core.NAME.image`; nothing given; the RV32 backend copies the loaded core's image into its code region, docs/cores.md §11, docs/rv32.md §16, `test/ir/core_load.gyr`; the other backends refuse it) |
| an argument a default fills in, a place borrowed for a `&T` parameter | nothing of its own: the type checker wrote them into the call (docs/exec.md §2) |
| `h.cancel()` | `cancel` |
| `x.leak()` | nothing (the value is consumed without being closed) |
| a call of a host manifest's `#[intrinsic] fn sys_NAME` (`--host`, docs/host.md §9) | its arguments as `i64` words (an integer or `bool` by its own signedness, a slice its `elem 0` address and its `len`, a struct of one integer field such as `Fd`, `Prot` or `MapFlags`, by value or by reference, that field, any other reference its address, each through `cast`), then on a Syscall host `%r: i64 = intrinsic syscall.NAME(nr, w0, …, w5)`, `nr` an immediate from the manifest's SYSCALLS, at most six words; on an Import host `%r: i64 = intrinsic import.SYM(w0, …, w7)`, `SYM` the C name of the IMPORTS entry (its Mach-O symbol without the leading `_`), at most eight (twelve on Windows, docs/windows.md §1); the words must be as many as the entry's `args`. Then `%r` as the declared result: an integer by `cast`, a one-field struct its field, unit nothing; a `Result<T, Errno>` in a slot: Err when `cast %r` to `u64` is `ge` −4095 (Linux: the errno is `neg %r`), or when `%r` is −1 (a `T` of 64 bits) or its low 32 bits are (Import: the errno is the `i32` at the address `intrinsic import.__error()` gives, `cast` to `&ram i32` and loaded); `set_tag`, the payload stored. `test/ir/host_syscall.gyr`, `test/ir/host_import.gyr` |
| `hal.host.exit(status)` (a host, docs/host.md §9.1) | `intrinsic exit(s)`, `s` the status as an `i32`, then `trap unreachable`: the process ends as when main returns (a `--statics` image writes its statics first), the AArch64 backend's `__gyr_exit`, the x86-64 one's `exit_group`. The part backends refuse it. `hal.host.mem_u8(a)`, `mem_word(a)` are no built-in: `cast` of `a` to `&ram u8` (`&ram usize`) and a `load`; `hal.host.addr(b)` and `addr_of(r)` the address `cast` to `usize`. `test/ir/host_exit.gyr` |
| an operator, associated function or method of a `simd<T, N>` or `mask<T, N>` (docs/simd.md §3) | `intrinsic simd.OP(…)`, the operation in the suffix and in `k`; a slice's lanes an `elem`, a `cast` to `&S simd<T, N>` and a `load` (docs/simd.md §4). The stage simd rewrites them per instruction set, adding its own `simd.load` and `simd.store` of a part (§5). `test/ir/simd.gyr` |
| a call of a `#[dispatch]` fn (docs/simd.md §8) | a call of its dispatcher, whose body lowering makes: `intrinsic cpu()` (the CPU's feature bits, a `u64`) at its first call, a `fnaddr` of the body chosen stored in the static `@F.fn`, then `intrinsic call_ptr(p, args…)`, the only indirect call of the IR, its callee field a body of the same signature, `sret` as a call's. `fnaddr` names a `#[c_callback]` fn or an `IRF_DISPATCH` body. `std.cpu.has(F)` is an immediate `bool`, the function's instruction set's answer. `test/ir/simd.gyr` |
| an assignment through a reference (a field or element of what a reference or slice points to, or `r = v` through `r`), in a `--check-roots` build for a host (docs/host.md §13.3) | before its store, `intrinsic root_check(a, size, lo0, hi0, …) "ROOTS"`: the place's address and bytes, `cast` to `usize`, and the current extent of each root root inference found for the place there (docs/roots.md §12), `[lo, hi)` as `usize`: a static's `global` and its size, a local's address and its size, an interior root that is a capped or growing array its `elem 0` and its `elem` at `len`; no extents when a root is none of these (a parameter's target, "a static") or there are more than four; ROOTS the roots as messages name them. The dump prints them after the operands. `test/ir/host_roots.gyr` |
| `v.to_bytes()` on a wire value | the value's address `cast` to `&S [u8; size]`, then the copy any value makes (`memcpy.S`) (docs/bytes.md §2) |
| `bytes.from_bytes<T>(data)` | a `call` of the instance `std.bytes.from_bytes<T>`, whose body lowering makes for T: the verifier of docs/bytes.md §2 (`synth_from_bytes`) |
| reading a link field (`n.next`, of type `&<uW> T` or `?&<uW> T`) | the field's address and its W bits (`cast`, `load`), both as `usize` (`cast`, sign-extending a `u8` through `i8`), `add`, `cast` to `&S T`; for `?&` a test of 0 and an `Option<&T>` in a slot (docs/bytes.md §5) |
| storing into a link field | `sub` of the target's and the field's addresses as `usize`; `ne 0` and, for W = 8, `intrinsic fits.i8` with a `trap overflow` when either fails; the `cast` to W bits stored through the field's address `cast` to `&mut S uW`; `None` stores 0 |
| `Pool(T, N)` (docs/bytes.md §5.1): `pool.len`, `pool[k]`, `pool.push(v)`, `Pool.new()` | the pool's address `cast` to `&S [T; N]` and `elem` k − 1 (after `check_lt` k − 1, len); the length's address as the pool's plus N × size(T) (`cast` to `usize`, `add`, `cast` back), `load` and `cast` to `usize`; push: `check_lt len, N`, the value into slot len + 1, the length stored, and the link `cast` from the slot number; `Pool.new()` stores length 0 (a static: zero-filled) |
| a pool link used as a reference (`cur = n`, `n.key`) | its slot in the static its type names: `global`, `cast` of the link to its integer and to `usize`, then as `pool[k]` (checked) |
| an integer or decimal literal of type `q<I,F>` | the immediate of its raw bits (v × 2^F, a decimal rounded to the nearest step) |
| a value generic `N` in a body | the immediate of the instance's value (§5) |

Some values need a word on how they are held:

- An index or slice bound of any integer type (the checker accepts any)
  is converted to `usize` with `cast` before its check: a negative signed
  index becomes a huge one and fails `check_lt`.
- An untyped integer (`let k = 3 * 4`) is folded to an immediate. A `for`
  over a range whose bounds are untyped counts in a `usize` register; where
  the counter is used as another integer type it is converted with `cast`.
- A scalar local declared `= undefined` (or with no value) starts as 0, so
  every path defines its register; tracking reads of undefined memory is
  not Phase 1 work.
- A `let` whose pattern is a tuple and whose value is a tuple literal binds
  element by element, without building the tuple.
- A `[T]` local initialised by a literal is a `[T; N]` of the literal's
  length, and a `[T]` constant a `[T; N]` of its value's (docs/comptime.md
  §4).
- A pattern that is a constant naming a variant without payload (`const
  Get: Method = Method.Get`, then `Get` or `(Get, "/")`) is the variant's
  test, `get_tag` and `eq` (docs/http.md §3, `test/ir/const_variant.gyr`);
  other constants are patterns only of scalar types, compared by `eq`.

Function values and trailing blocks are compile-time entities (the
concept: "a higher-order function compiles to exactly the loop it looks
like; no closure objects or function pointers"). A function with a
parameter of `fn` type is never a function of its own in the IR: each of
its calls is expanded **inline** in the caller, with each `fn` parameter
bound to what the call passes — a named function (so `f(x)` in the body is
a direct `call` of it) or the trailing block (so `f(x)` expands the
block's body in place, with the block's parameters bound to the
arguments). A `return` inside an expanded function goes to the end of its
expansion; a `return` inside a trailing block leaves the function that
contains the block, as the concept says. Expansion nests at most
`IR_MAX_INLINE` (8) deep, which also bounds how far lowering recurses
beyond the AST. A local of `fn` type bound to a named function is the
same compile-time binding.

## 5. Monomorphisation: what lowering does and what task 12 owns

A function is identified by its declaration, its type arguments, and the
space of each of its space-generic reference parameters (a parameter whose
type is `&T`/`&mut T` with no space). Each distinct combination is one
`struct ir_func`, named `name<T, U>` for type arguments and `name[flash]`
(one space per space-generic parameter, in order) when any of those is not
ram. The all-ram instance of a function without type arguments has the
plain name. Outside the root module a name is qualified by its module
(`crc16.compute`).

On a part that reads flash with the loads it reads RAM with (a Cortex-M
or a RISC-V part), the instances for flash and RAM arguments are the same
code, and `pass_mono` merges them (docs/passes.md §3); lowering still
makes them, so what it refuses for a flash instance (storing its
reference where the type names no space, §8) it still refuses.

A value generic (`<N: usize>`, docs/bytes.md §6.2) is a type argument
too: its value is a `TY_VALUE` in `targs`, the name prints it
(`std.bytes.frame<13>`), and substitution evaluates the array lengths
that mention it, so the instance's types have fixed sizes. Lowering
recomputes it as the checker does: from an argument's array length, the
explicit arguments, or a named argument the checker marked as binding it
(the argument's type is the `TY_VALUE`). A method call on a value of a
generic type bounded by a trait (docs/bytes.md §6.1) is lowered in the
instance, where the receiver's type is concrete, as a call of that type's
method. `std.bytes.from_bytes<T>` is an instance like any other; only its
body is made by lowering instead of lowered from the tree.

A function that pushes through a parameter, or onto the growing array it
returns, is also identified by the data stack (and the `max =`) of each
such array (`ir_func.dskey`, docs/stacks.md §7): `append{ds0}`,
`append{ds1 max 4}`. The keys come from the call's arguments; the eager
lowering (`--after lower`) has none and refuses a push in such a body.

`ir_lower()` lowers every non-generic function with a body in every loaded
module, then every instance that a lowered call reaches, until none is
pending; this is `gyr ir --after lower`. Type arguments of a call are
recomputed from the call's typed arguments and result (the checker's
unification, repeated). `ir_lower_fn(prog, decl, targs, n)` lowers one
instance, with everything it reaches, and returns it.

The whole-program passes (task 12, docs/passes.md) lower **on demand**
instead: `ir_lower_start()` makes an empty program, `ir_lower_entry()`
makes an entry point's signature, and `ir_lower_body()` lowers one
function's body, whose calls make their callees' signatures and nothing
more. `pass_reach` lowers the plain functions the entry points reach,
`pass_mono` the instances (it owns monomorphisation: instantiating what is
reached, then merging identical instances by redirecting callee pointers
and recording each survivor's `merged` list). Functions that are not
lowered at all: generic functions themselves, type functions (`-> type`),
functions with a `fn` parameter (always expanded inline), and the
methods a trait declares (a call through a bound calls the type's own
method instead, docs/bytes.md §6.1).

## 6. The verifier

`ir_verify(prog, f, msg, n)` checks one function (or, with `f == NULL`,
every function) and returns 0, or -1 with a message that names the
function, the block, and the instruction as the dump prints it:

```
ir: fn pick, bb2, instruction 1 '%5: u8 = add %3, 1': register %3 may be used before it is defined
```

It runs after every stage in builds with `GYR_DEBUG` (`DEBUG=1`), and in
any build with `gyr ir --verify`. A failure is a compiler bug: the driver
prints the message and aborts. With `f == NULL` it checks every function
whose body is lowered; a function reached but not instantiated yet (after
`pass_reach`) has only its signature, which calls are checked against.
The rules:

1. **Blocks.** Every block has at least one instruction, ends in exactly
   one terminator, and has no terminator before it. Every successor is a
   block of the function.
2. **Definitions.** Every register is defined on every path from the entry
   before each use: a forward must-dataflow over the CFG (iterative
   worklist, no recursion), where the entry defines the parameters.
   Blocks unreachable from the entry are not checked (lowering removes
   them anyway). An instruction with a destination defines it.
3. **Types.** Registers have types; operands must agree with the opcode:
   binary arithmetic takes two operands of the result's type (an integer,
   or a unit quantity for `add`/`sub`); comparisons take two operands of
   one type and give `bool`; `cast` goes between integers (or from
   `bool`), or between two references (not slices) of one space, or
   between such a reference and `usize`, or between a pool link and the
   integer of its width; `cbr`'s condition is `bool`; checks take integers (`usize` for
   `check_lt`/`check_le`); `load`/`store` take a reference whose space is
   the instruction's space and whose target is the value's type (or an
   immediate address in `io`); `store` never writes flash or eeprom;
   `memcpy`'s destination is a ram or mapped reference and both sides point at its
   type; `field`, `elem`, `payload`, `get_tag`, `len` and `mkslice` take a
   reference to the right kind of aggregate and give the right
   reference type; `call` passes one argument per parameter, each of the
   parameter's type, and its destination matches the callee's result
   (a register of the result type, an `sret` address, or none); `ret`
   returns the function's result type (nothing for unit, `never` or an
   `sret` function); `future` and `spawn … wait` call an async function
   and give a `Future<T>`/`Handle<T>` of its result; a plain `spawn` has
   no register destination and writes through a ram reference to
   `Result<Handle<T>, Busy<f>>`, where `T` is the callee's result and
   `Busy<f>` has one field per parameter of the callee, of the type it
   takes (an aggregate passed `byval`: the type it points at);
   `await_take` reads a future or handle of its result type. One relaxation: a `call` of a function that
   absorbed merged instances (`ir_func.merged`, docs/passes.md §3) may
   pass arguments, and receive a result or an `sret` destination, whose
   types only have the same **representation** as the callee's
   (`ir_same_rep`: integers of one width and byte order whatever their
   sign, references of one space to targets of the same representation,
   arrays of one mode and length, structs and tuples of one layout with
   fields of the same representation, `Option`/`Result` of one size over
   payloads of the same representation), since the caller still uses the
   types of the instance that was merged away. Another: on a part that
   reads flash with RAM's loads (docs/passes.md §3), an operand may be a
   flash reference where a shared ram reference to the same target is
   taken, or a ram one where a flash one is (`ir_same_rep_mapped`).
4. **Placement.** `isr_enter` only as the first instruction of an `#[isr]`
   function's entry; `isr_exit` only in one, and `ret` never in one;
   `await_point` and `select` only in async functions.
5. **After async lowering** (`ir_program.async_lowered`, set by stage
   `async`): no async instruction (`future`, `await_point`, `await_take`,
   `spawn`, `cancel`, `select`, the intrinsics `block` and `wait`), no
   register of type `Future<T>` or `Handle<T>`, and no function flagged
   async. (The pass makes every `Handle<T>` in a type, in a register, a
   slot or an instruction, the `u8` slot index: `Result<u8, Busy<f>>`.)

Task 12 and task 13 call the verifier after each of their passes (the
driver does, per stage); `syscall` names its call and takes an immediate
number and at most six `i64` words, `import` names its symbol and takes at
most twelve (eight on the AArch64 and System V hosts, which the lowering
holds to; twelve for a Win64 import, docs/windows.md §1), and each gives an `i64` or nothing (docs/host.md §9); `exit` takes an
`i32` status and gives nothing (docs/host.md §9.1); `thread_start.NAME`
takes a slot's address and gives an `i64`, its `k` the thread program it
starts (docs/threads.md §5), `thread_reap` takes a slot's address,
`thread_exit` takes an `i32` status (a thread program's `hal.host.end`,
docs/threads.md §2), and none of them is lowered for a part; `wait` takes a reference to an `Atomic<bool>`
and gives a `Future<()>`; `spin` takes a `Duration` (a register of that
type, or an immediate) and gives nothing.

## 7. The dump

`gyr ir FILE… [--target NAME] [--std DIR] [--after STAGE] [--verify] [-v]`
runs the front end exactly as `gyr check` does, then lowers and runs the
whole-program passes. `--after` names the stage whose output is printed:
`lower` (task 11's eager lowering of everything), `reach`, `mono`,
`mconst`, `checks`, `checkfree` (docs/passes.md), `flatten`
(docs/passes.md §9.1), `async` (docs/async.md), `inline` (docs/passes.md
§9), `vectorize` or `simd` (docs/simd.md §12, §5); the default is the last,
which is what the backend consumes. The dump:

```
static @count: Atomic<u8> in ram = 0

fn tick() isr(TIMER0_OVF) {
  var %0 t: u8
bb0:
  isr_enter
  …
  isr_exit
}
```

- statics first, in the order they were created: `static [var] @name: T
  in SPACE [= value]`;
- then functions in lowering order. The header is `fn name(params) -> T`
  followed by flags (`async`, `isr(VECTOR)`, `main`, `start` (the micro
  executor's run, docs/exec.md §1), `trap` (the `#[trap]` hook), `init` (a Cortex-M manifest's start-up hook,
  docs/thumb.md §3),
  `checkfree`, `pool(N)`); a parameter is `%N name: T`, with `byval` for an aggregate
  passed by address and `sret` for the result's destination;
- the body lists named registers (`var %N name: T`) and slots (`slot $N
  name: T`), then the blocks. A block is `bbN:` and its instructions,
  indented by two spaces;
- an instruction with a result prints `%N: T = …`; checks and traps end
  with `@line:col` of their span;
- after the passes: the table of bound vectors first (`vector 5
  TIMER0_OVF -> @tick`), a reached function not instantiated yet with
  the body `// pending: instantiated by pass mono`, and a comment line
  `// merged: sum<i8>` above a function that absorbed merged instances
  (docs/passes.md §8);
- after async lowering, between the vectors and the statics: the task
  table, one line per task (`task 1 blink: 1 slot from 1 in
  @blink.slots, poll @blink.poll, cancel @blink.cancel`, and `, main`
  for async main), then each state struct with its size and its fields
  at their offsets (`state blink.state: 3 bytes {` … `  1 led: Output`
  … `}`), a field that overlaps earlier ones followed by
  `(shares bytes with …)`, then a blank line;
- an immediate operand of `ret` in a function returning `bool` prints as
  `true`/`false`.

## 8. Not supported by the Phase 1 IR

Each of these is reported at the expression with `… is not supported by
the Phase 1 IR` (and lowering of that function stops); the front end
accepts them, but Phase 1 has no code for them:

- anything the type checker could not type yet (`TY_ERROR`): the std
  collections other than the built-in `Pool(T, N)`, iteration helpers, methods on a generic
  receiver that no trait bound gives (one bounded by a trait is
  supported, docs/bytes.md §6.1), associated functions other than
  `Atomic.new`, `io.*` outside comptime, `impl Trait` parameters, a
  trait's default method bodies;
- `f64` values on a target without `CAPS.fpu64` (every part), and `f32`
  values on a part without `CAPS.fpu32` (§2.6; `f32 on a part without a
  single-precision FPU (CAPS.fpu32)`, `f64 (it needs the capability
  fpu64, which no part has, and there is no software floating point)`;
  docs/simd.md §10). The eager lowering (`ir_lower`: `gyr ir` before stage
  reach, test/ir_corpus.sh) does not lower on its own a function whose
  signature names such a float: std.fmt's float conversions (docs/fmt.md
  §11.3) are in every program that uses fmt, and are lowered only where a
  lowered function calls one, which on such a target is the error;
- a growing array (`[T; >..]`, `[T; >..<]`) inside a struct, a tuple,
  an enum, an `Option` or another array, a reference to one inside such
  a value, a growing array in a function no entry point reaches, and a
  push onto a caller's growing array in a function lowered without a
  call (the eager lowering): growing arrays are lowered as data stacks
  (§4, docs/stacks.md §7); frozen arrays (`[T]`) by value outside a
  static;
- a varint inside a record (a struct, an enum payload, an array): it is
  inline and variable-width there, so the record has no fixed size; a
  varint value (a local, a parameter, a result, in an `Option`) is
  supported, as a 32-bit unsigned scalar (docs/bytes.md §3);
- relative links wider than 16 bits, an in-array link value outside a
  field (a local declared with such a type), and a reference to a link
  field; in-array links (`&<u8> T`, `&<u16> T`, `?&<…> T`) in their
  fields, and pool links (`&<u8 in pool> T`, values anywhere) are
  supported (docs/bytes.md §5);
- of `Pool(T, N)`, what Phase 1 does not have: `free`, `Pool(T, N, gen)`,
  iteration, `push` on a pool that is not a static (docs/bytes.md §5.1);
- calls of functions without a body (`extern "C"` is Phase 2);
- `program`, `shader` and `core` blocks (parsed as opaque; Phase 1 has no
  `core` entry points);
- a function value that is not a compile-time binding (stored in a
  struct or static, returned, or a local bound to anything but a named
  function), and expansion deeper than `IR_MAX_INLINE`;
- `comptime e` inside a generic function (evaluated per instance, which
  the comptime interpreter does not do);
- a generic function whose type arguments cannot be recomputed from the
  call;
- functions with comptime (`T: type`) parameters (value generics,
  `<N: usize>`, are supported: §5), and arrays sized by a comptime
  parameter outside an instance that fixes it;
- integers without a width where a value is needed (`let a = [1, 2]`):
  give the binding a type;
- `==`/`!=` on structs and arrays (the type checker refuses structs at
  the top level), and on enums, `Option`s, `Result`s and tuples whose
  values hold a reference, a slice, a `Str` or an array (see "Equality
  of aggregates", §2), or that nest deeper than `EQ_MAX_DEPTH` (16);
- storing a reference whose space is not ram into a location whose type
  names no space, or returning one through a result type that names no
  space when the instance cannot tell its space;
- a range used as a value other than in `for`, indexing or a pattern;
- one value that is a reference to different spaces on different paths
  (an `if` choosing between a ram and a flash reference);
- `Atomic.new` and `Critical.new` outside a static's initialiser;
- a unit quantity whose value does not fit its type's layout (Frequency
  is 4 bytes of Hz, Voltage 2 bytes of mV, Cycles 4 bytes; a Duration is
  8 bytes of ns and holds any value comptime makes);
- a static initialiser that is not a constant expression (§3).

Variable-mode enums and `extern` functions are already refused by the
front end. `return e from f` is lowered (§2, "return … from").

## 9. What the passes add to the program

Task 12 (docs/passes.md) records on the structures:

- `ir_program.entries`, `library`: the entry points and whether the root
  module has no `main` (library mode); `vectors`: each bound vector with
  its number and handler; `checks`: the checks that remain, with their
  function, reason, span and text; `log`: where `-v` reports go;
- `ir_func.size`: the size of an instance: pass_mono's estimate (IR
  instructions), replaced by its bytes when the AVR backend runs
  (docs/avr.md §8); `merged`: the names of the instances merged into it;
  `mark`: scratch for whichever pass is running (the backend numbers the
  functions with it);
- `ir_static.id`: the static's creation order, which keeps the order of
  the dump when a pass drops statics and a later lowering refers to one
  again.

Task 13 (docs/async.md) records:

- `ir_slot.decl`: the local or parameter declaration a slot holds (set
  by lowering for every local bound to a slot), which is how the affine
  values the type checker finds owned at an await are found in the IR;
- `ir_program.async_lowered` (rule 5), `states`: each machine's state
  struct field by field (`struct ir_state`: name, type, size, fields
  with kind and offset, poll and cancel functions), and `tasks`: the task
  table (`struct ir_task`: the machine, its slot count, the global index
  of its first slot, the static that holds the slots, and whether it is
  async main).

## 10. Limits

| limit | value | where |
|---|---|---|
| `IR_MAX_INLINE` | 8 | nested expansions of functions with `fn` parameters |
| `IR_MAX_ARGS` | 64 | arguments of one call |
| `IR_MAX_FUNCS` | 4096 | functions (instances) in a program |
| `IR_MAX_REGS` | 65536 | registers in one function |
| `IR_MAX_BLOCKS` | 65536 | blocks in one function |

Hitting a limit is an error naming it. Tables below a limit grow by
doubling in the IR program's arena.

## 11. Programs (task 36)

With core blocks the driver lowers one IR program per core
(`ir_program.core`: 0 for fn main's, N for the block of core N, which
`pass_reach` roots alone) and runs every stage on each; `ir_link` then
moves core N's into core 0's (docs/cores.md §2): its functions renamed
`coreN.F` (its block stays `core.N`) with `ir_func.core` N, its statics
but those of a declaration core 0's has that are immutable or the
program's own (shared or immutable: one address; the standard library's
mutable statics and the async lowering's are each program's) and the
image's own (`ds.region`, `ds.topK`, a program's Image, sizes tables: one
by name), its vectors (by number, both handlers of a vector both bind),
its checks, machines, inlined functions and entries; the verifier runs on
the linked program (stage `link`). After the last stage
`ir_merge_copies` drops each `coreN.F` whose body is core 0's `F`'s, its
calls going to `F` (`IRF_SHARED`; stage `merge` verified). The dump
marks the block `core(N)` and the manifest's start method `launch`
(`IRF_CORE`, `IRF_LAUNCH`); `test/ir/cores.gyr`.
