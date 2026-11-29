# std.bytes — the specification of `std/bytes/bytes.gyr`, and of what the compiler does for it

This file is the spec of Phase 1's `std.bytes` (task 19): byte images of
wire values (`to_bytes`, `from_bytes`), the varint coding, and framing with
COBS, a CRC-8 and a zero delimiter (`frame`, `Framed`); and of the compiler
support they rest on, in `src/types.c` and `src/check.c` (the type rules),
`src/ir_lower.c` (the lowering) and `src/ir.c` (the verifier): fixed point
`q<I,F>`, the `varint` value, relative links, the push-only `Pool(T, N)`
and the generational `Pool(T, N, gen)` (Phase 2, task 33, §5.2),
value generics, method calls on a trait-bounded generic, and the verifier
`from_bytes` is made from.
docs/ir.md, docs/avr.md and docs/sim.md say where their own code changed.
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

doc.pdf: "`wire` layout is alignment 1, little-endian unless a field is an
endian type, no usize, and is the same bytes on every target; it is what
to_bytes/from_bytes require"; "A wire-layout struct already is its byte
image; verification is a pass over it; COBS + CRC framing for streams"
(Tier 0); the bridge example's `bytes.frame(f.to_bytes())`, `var framed =
bytes.Framed(rx, max = 32)`, `bytes.from_bytes<frame.Sample>(await
framed.next())`; "from_bytes verifies every tag, length and link before
the bytes become a value".

The whole module is Tier 0: no data stacks; every buffer is a fixed array
whose size comes from a type (§6.2).

## 1. The module

`use std.bytes` (or `use bytes`) loads `std/bytes/bytes.gyr`:

| item | what |
|---|---|
| `enum Error { Short, Tag, Length, Link, Null, Varint }` | why bytes are not a value (§2) or a varint (§3) |
| `from_bytes<T>(data: &[u8]) -> Result<T, Error>` | the verified value whose bytes start `data` (§2) |
| `varint_len(v: varint) -> usize` | the length of v's coding (§3) |
| `put_varint<N: usize>(out: &mut [u8; ..N], v: varint) -> Result<(), Error>` | appends v's coding (§3) |
| `struct Varint { value: u32, len: usize }`, `get_varint(data: &[u8]) -> Result<Varint, Error>` | reads a coding (§3) |
| `crc8_update(crc: u8, b: u8) -> u8`, `crc8(data: &[u8]) -> u8` | the CRC of frames (§7) |
| `frame<N: usize>(data: [u8; N]) -> [u8; ..N + (N + 1) / 254 + 3]` | data as a frame (§7) |
| `Framed<R: UartRx, max: usize>(rx: &mut R) -> Frames<R, max>` | frames read from rx (§7) |
| `async fn next(f: &mut Frames<R, max>) -> &[u8]` | the next good frame (§7) |

and every wire value of fixed size has the built-in method `v.to_bytes()`
(§2). The built-in `Pool(T, N)` (§5.1), with `Pool.new()`, `len`,
indexing from 1 and `push`, is what doc.pdf's pool links number slots
in. The byte source of `Framed` is `hal.traits.UartRx` (§6.1).

## 2. Byte images: `to_bytes` and `from_bytes`

**Which types have one.** A type has a byte image when it is one of these,
at every depth reached by value (`wire_why`, types.c):

- integers other than `usize`, `isize` and `varint` (a varint has no fixed
  size, §3), the byte-order types, `q<I,F>`, `bool`, `bits(uN) {…}`, the
  unit quantities;
- a struct declared `wire`, or one of Gyr's default layout that is wire
  layout by construction: its fields sit where wire would put them, with
  no padding (doc.pdf's tree `Node`: "wire-layout by construction (no
  padding, no usize)"); one with padding is refused (`struct P has
  padding; declare it wire`);
- an enum (its own layout: the tag, then the payload at its natural
  alignment), `Option<T>`, `Result<T, E>`, a tuple;
- a sequential array `[E..; ..N]` of a variable-mode enum: the byte
  length, then N bytes, each element its tag and its packed payload
  (docs/enums.md §9: from_bytes checks each tag and that the last element
  ends at the length);
- `[T; N]` and `[T; ..N]` (the length prefix, then N elements), and
  `Pool(T, N)` (its N slots, then its length, §5.1), `Pool(T, N, gen)`
  (its N slots, its N generations, its length, §5.2);
- a relative link `&<u8> T`, `&<u16> T`, `?&<…> T`, and a pool link
  `&<u8 in pool> T` (§5). A plain reference is an address, not bytes.

The type must have a fixed size (no `[T]`, no varint inside a record).

**`v.to_bytes()`** gives `[u8; size]`, the value's bytes as its layout lays
them out: a copy of the value. It is a built-in method (a method of the
receiver's module of that name wins). The lowering views the value's
address as the array's (a `cast` between two references of one space,
docs/ir.md §2) and copies from it like any value (`memcpy`).

**`bytes.from_bytes<T>(data)`** gives `Ok(v)` when the first `size(T)`
bytes of `data` are the bytes of a value of T, and copies them out; bytes
past `size(T)` are not looked at. Otherwise `Err(e)`, the first failure in
the order the walk meets it:

| `Error` | when |
|---|---|
| `Short` | `data` is shorter than T |
| `Tag` | a `bool` is not 0 or 1, or an enum, `Option` or `Result` tag names no variant (for an enum: none of the declared tag values) |
| `Length` | a `[T; ..N]` or a `Pool(T, N)` holds a length above N; a sequential array's element ends past its length (docs/enums.md §9) |
| `Link` | an in-array link is outside the elements of its array, or lands between two of them; a pool link is above its pool's length (§5); a generational pool link names slot 0 or one above the length, or carries an even generation (§5.2) |
| `Null` | a link of a type without `?` is 0 |

The walk visits T in layout order: struct and tuple fields in order;
an enum, `Option` or `Result` by its tag, then the payload of that
variant; every element of a `[T; N]`, the first `len` of a `[T; ..N]`
and the slots `1 ..= len` of a `Pool(T, N)` (after its length check), in
a loop. Integers and the rest need no test.
A type that needs no test anywhere (`[u8; 4]`) is just the length check
and the copy.

A link's array is the innermost array around the link, in T, whose
element type is the link's target type, and a pool link's pool the
innermost `Pool` of its target type (its number is a slot of the pool
being verified, whatever static its type names); T must have one for
each link (the checker says which link has none). `Node { next: ?&<u16> Node }`
alone cannot be verified: nothing in it says where the other nodes are;
`[Node; 8]` and `struct List wire { nodes: [Node; 8] }` can.

**The compiler makes the verifier.** `from_bytes` is declared
`#[intrinsic]` without a body; the type checker checks that T has a byte
image and its links have arrays (`from_bytes cannot verify T: why`, at the
call, when T is known there), and each instance `std.bytes.from_bytes<T>`
is an ordinary IR function whose body lowering writes for that T
(`synth_from_bytes`, ir_lower.c): `len` of `data` against the size, the
address of its first byte viewed as `&S T` (`elem`, `cast`), the walk
above as loads, `get_tag`s, compares and loops, one block per `Err`
variant (`set_tag` of the `Result`, then of the `Error`), and on success
`memcpy` into the `Ok` payload. It is reached, specialised, merged and
inlined like any instance, and `gyr ir`, `gyr size --why` and `gyr
timing` show it. `data` may be in any space (a flash table is copied with
`lpm`). The verifier keeps no state: no data stack, and no RAM beyond its
frame.

**The trapping form.** doc.pdf lists among the traps "a failed
from_bytes in a context that demanded one", and writes such contexts as
`.expect("ble init")`. `r.unwrap()` and `r.expect("why")` on any `Result`
or `Option` give the payload of `Ok` or `Some`; on `Err` or `None` they
trap with reason `unwrap` (code 7, docs/avr.md §7; `hal.power`'s
`Reason.Unwrap`), so `bytes.from_bytes<S>(&d).expect("frame")` is a
`S` or a reset whose boot record says why (`test/exec/trap/unwrap.gyr`
and `unwrap.run.sim`). Each takes the receiver by value (an affine
payload moves out). `expect`'s message must be a string literal; on a
part it is dropped (the trap's reason and address are what the reserved
word holds, and the image keeps no strings for it), and under `comptime`
a failure is an error that prints it: `expect("digit") found Err`,
`unwrap found None` (`test/comptime/err_unwrap.gyr`). The IR is a tag
test whose failing arm is `trap unwrap` (docs/ir.md §7,
`test/ir/unwrap.gyr`); `gyr size --traps` lists each site.

**Not in Phase 1.** doc.pdf's "then a copy or a borrow": Phase 1 copies.
A borrow (`&T` into `data` after the check) needs the root analysis to
know that the result is rooted at `data`, which it does not for a
function without a body (docs/roots.md §4).

## 3. `varint`

doc.pdf: "varint is a variable-width integer for inline lengths and
compact records". Phase 1 decides what the concept leaves open:

- **Values.** A varint's value is in a `u32`'s range. It is a storage
  format, as the type checker already said: arithmetic converts with `as`
  (`n as varint`, `v as u32`), and a literal needs `as` too.
- **Held as its value.** In registers, slots, tuples, `Option` and
  `Result` a varint is 4 bytes, unsigned, alignment 1 (`type_layout`); the
  IR treats it as a 32-bit integer (`cast` to and from integers like a
  `u32`'s; docs/ir.md §8 no longer lists it).
- **Inline in a record it is its coding.** A varint field of a struct or
  enum payload, or an element of an array, is variable-width, so the
  record is variable-size (`gyr check --layout` says so), which the
  Phase 1 IR does not hold by value; `from_bytes` and `to_bytes` refuse it
  (no fixed size). The coding is read and written with the functions
  below. This is why `Varint.value` is a `u32`.
- **The coding** is unsigned LEB128: seven bits a byte, the least
  significant group first, bit 7 set on every byte but the last; 1 to 5
  bytes (`varint_len`: < 2^7 one byte, < 2^14 two, < 2^21 three, < 2^28
  four, else five).
- `put_varint(out, v)` appends v's coding to a `[u8; ..N]`, or gives
  `Err(Short)` and leaves `out` as it was when it does not fit.
- `get_varint(data)` reads the coding at the start of `data` and gives the
  value and the bytes it took; `Err(Short)` when `data` ends inside it,
  `Err(Varint)` when the fifth byte has more than the top four bits
  (beyond 32 bits, or a sixth byte) or the coding is not the shortest of
  its value (a last byte of 0 after others), so every value has exactly
  one coding and a round trip gives the same bytes.

## 4. Fixed point `q<I,F>`

doc.pdf's `Sample` holds `temp: q<8,8>`, so Phase 1 has the type, as
little of it as that needs. `q<I,F>` is a built-in type name with two
constants: I integer bits (sign included), F fraction bits, I ≥ 1 and
I + F one of 8, 16, 32, 64 (`q<I,F> takes two constants …` otherwise). A
value is a signed integer of I + F bits, its raw bits, standing for raw /
2^F; in the type table it is a `TY_INT` with `INT_FIXED`, `bits` I + F and
`len` F, so layouts, the IR and the backend treat it as that integer.

- Literals: an integer literal `1` is 1 × 2^F, a decimal `21.5` is rounded
  to the nearest step (half away from zero); the integer part must fit.
- `+`, `-` (checked, `+%`/`-%`, `+?`/`-?`), unary `-`, `==` and the
  ordering comparisons, as for the integer.
- `as` converts between `q<I,F>` and an integer of its width only, keeping
  the raw bits (`t as i16`, `raw as q<8,8>`). Anything else (`*`, `/`,
  shifts, bit operations, other casts) is an error: Phase 1 has no
  rescaling.

## 5. Relative links

doc.pdf: "`&<u16> T`, `&<u8 in pool> T`, `?&<u16> T`: the same link
stored as a narrow offset: from the field itself to a target in the same
array, or as a slot number in a named pool … in-array offsets use 0 (the
field itself) as null. Position independent."

**Representation.** A link field of `&<uW> T` holds W bits (W = 8 or 16;
wider links are refused in Phase 1): a displacement, read as a two's
complement W-bit number, from the field's own address to the target's.
0 is null: `?&<uW> T` is `None`, and a `&<uW> T` may not hold it. So a
`&<u8>` link reaches 128 bytes back and 127 forward; a `&<u16>` one,
on a 16-bit address space, anywhere. The bytes are the same wherever the
structure is (in RAM, in flash, in a frame), which `to_bytes` relies on.

**Reading and writing.** A link reads and writes as the reference it
stands for: the type checker gives the field access `n.next` the type
`?&Node` (`&mut` if the link is), in the space of the reference it was
reached through. Lowering (`link_read`, `link_put`, ir_lower.c, in the IR
and not the backend):

- reading: the field's address and the displacement (sign-extended for
  W = 8) as `usize`s, `add`, and a `cast` to the reference; for `?&` a
  test of 0 and an `Option` built in a slot;
- writing `n.next = r` (or `Some(r)`): `sub` of the two addresses; a
  displacement that does not fit W bits, or is 0 (a link to its own
  field), traps (`overflow`); `None` stores 0.

The roots pass already treats a link as a reference rooted at its
container (docs/roots.md §1), so a link read out of a local cannot leave
the function. A struct literal takes `None` for a `?&` link (any other
value is an error at it, `test/types/err_link_literal.gyr`: a `?&T` value
once went through and was stored as an address); a non-null
link is set by assignment in place (`var r: Ring = undefined`, then
`r.cells[i].next = &r.cells[j]`), because the displacement depends on
where the field is. A whole structure moves as bytes (`to_bytes`,
`from_bytes`, copies), links and all, and stays right; one element copied
out of its array on its own keeps displacements that now point
elsewhere, which Phase 1 does not catch (the write hook of docs/sim.md
§9.3 does, in tests). A reference to a link field (`&n.next`) is refused.

**Pool links** (`&<uW in pool> T`) are slot numbers in the pool `pool`,
a static `Pool(T, N)` (§5.1): 1 to N, 0 the null of `?`. They are marked
in the type (`REF_POOL`, with the pool's declaration), so a link names
its pool. A slot number means the same wherever it is, so unlike an
in-array link a pool link is a value anywhere (a local, a parameter, an
`Option`): one byte for `u8`, a scalar the IR holds as its integer.
Where a reference is wanted (`cur = n` for `cur: &mut Node`, `n.key`),
it reads as the reference to its slot in the static it names, its
number checked against the pool's length (bounds); the type checker lets
a pool link stand for `&mut T` (a pool's slots are written through it,
§5.1). The roots pass roots every pool link at the static its type
names (docs/roots.md §1).

### 5.1 `Pool(T, N)`

doc.pdf: "`std.collections.Pool(T, N)` is a grow-only array (fixed on
Tier 0) with a hidden freelist and this API: push(v) returns a link to
the slot it reused or appended, free(link), len, indexing and iteration",
and its tree example (`static pool: Pool(Node, 64) = Pool.new()`, then
`pool.len`, `&mut pool[1]`, `pool.push(Node { key: key })`, links
followed with `cur = n`). Phase 1 has the push-only part of it, built in
(like `Atomic`, a name every module sees; doc.pdf's home for it is
`std.collections`, whose other containers are docs/collections.md):

- **The type** `Pool(T, N)`, 1 ≤ N ≤ 65535, is opaque (`TY_OPAQUE`
  "Pool", printed `Pool(Node, 64)`). Its layout is the N slots of T, one
  after another, then the length, one byte up to 255 slots, else two;
  alignment 1. doc.pdf's `Pool(Node, 64)` is 64 × 4 + 1 = 257 bytes (the
  concept counts the 256 of the tree), and its image is those bytes.
- **`Pool.new()`** is an empty pool (length 0), its type from where it
  goes; a static's initial value is zero-filled.
- **`pool.len`** is the number of slots in use, a `usize`; they are slots
  1 ..= len.
- **`pool[k]`** is slot k, k an integer from 1 or a pool link of T; a k of
  0 or above len traps (bounds). `pool[link]` reads any pool by the
  number in a link, which is how a copy of a pool (one from `from_bytes`)
  is walked: the link's type names the static, the number fits any copy.
- **`pool.push(v)`** writes v into slot len + 1 and gives the link to it,
  of type `&<uW in P> T`, W = 8 up to 255 slots, else 16, P the static
  `push` was called on (the receiver must be a static: the link names
  it). A full pool traps (`bounds`): Phase 1 has no `free` to make room,
  so a pool that is full stays full, and a trap says so at once rather
  than an `Option` that every call site would have to handle; push's
  result may be dropped (doc.pdf's first `pool.push`).
- A static `Pool` is written through `push` and its slots even without
  `var` (doc.pdf writes `static pool`): it holds its own mutability, as
  an `Atomic` does.
- **`pool.to_bytes()`** and **`bytes.from_bytes<Pool(T, N)>(data)`**
  (§2): the image, and its verification: the length at most N (else
  `Length`), then every slot in use walked, where a pool link of T must be
  0 only where `?` allows it (else `Null`) and at most the length (else
  `Link`).

**Not in Phase 1**: `free(link)` and the free list, so slots are never
reused and no link goes stale (Phase 2 frees only a `Pool(T, N, gen)`,
§5.2: `free needs Pool(T, N, gen): Pool(Node, 8) is push-only, …`);
iteration; a `Pool` that is not a static (its `push` cannot name it); a
pool in flash or EEPROM.

### 5.2 `Pool(T, N, gen)`

doc.pdf: "`Pool(T, N, gen)` adds one generation byte per slot that links
carry; a stale link then returns None instead of the new occupant, which
is the option to pick when a logic bug would be expensive"; the plan
(Phase 2, task 33): "one generation byte per slot, incremented on free,
carried in links as a second byte; a dereference through a stale link
yields None for the ? form and traps otherwise". It is §5.1's built-in
type with a comptime flag: the type is generic over it, and every
operation is lowered for the instance it is called on, so a `Pool(T, N)`
has none of what follows (no generation storage, no compare, no second
link byte: its layout, IR and code are §5.1's, byte for byte).

- **The flag** is the bare name `gen`, doc.pdf's spelling, as the third
  argument: `static tree: Pool(Node, 64, gen) = Pool.new()`. The resolver
  does not look it up (resolve.c), so it needs no declaration; anything
  else there is an error (`Pool's third argument is the flag gen, as in
  Pool(Node, 64, gen)`). The type prints `Pool(Node, 64, gen)` and is
  the opaque "Pool" with a third argument (`pool_gen`, types.c).
- **At most 255 slots** (`Pool(T, N, gen) has at most 255 slots: …`):
  a link is the slot number in one byte and the generation in a second.
- **Layout**: the N slots, then N generation bytes, one per slot, then
  the length (one byte); alignment 1. So `(size(T) + 1) × N + 1` bytes,
  and the image `to_bytes` gives is those bytes.
- **Links** are written as for a plain pool, `&<u8 in tree> Node` and
  `?&<u8 in tree> Node`: whether the static the link names is declared
  with `gen` decides what the link is (read from the static's declared
  type, so a struct may name a pool declared after it; `REF_GEN`,
  types.h). A generational link is two bytes, the slot number then the
  generation, alignment 1; the IR holds it as a u16 (slot in the low
  byte). `&<u16 in tree>` is an error. Doc.pdf's `Node` with its two
  links is 6 bytes instead of 4. A link into a generational pool and one
  into a plain pool are different types (they name different statics,
  and only one has a generation); a pool indexed by the other kind's link
  is an error that says so.
- **Generations.** A slot is live while its generation is odd, free while
  it is even; a static's are zero-filled (never used). `push` sets the
  slot's generation to the next odd number, `(g + 1) | 1`, and the link
  it gives carries it; `free` adds one, to even. So a generation counts
  the changes of its slot: the plan's "incremented on free", and on reuse
  too, which is how a free slot is told from a live one without a free
  list or any byte beyond the one per slot. **Wrap**: generations are a
  byte, so a link survives 127 reuses of its slot and reads as None after
  each; at the 128th reuse (the 129th push into the slot) its generation
  comes back and the old link reads the new occupant, a valid value of
  the right type, as a plain pool's stale link always does (doc.pdf: "a
  pool link is only as fresh as its generation byte says").
- **`pool.push(v)`** appends, slot len + 1, while len < N; when the pool
  is full it takes the first free slot (the lowest number whose
  generation is even), and with none it traps (`bounds`), as a full plain
  pool does. Appending first keeps push O(1) until the pool has filled
  once; the scan costs at most N byte tests after that. `len` is the
  slots pushed into, freed or not (the grow-only array's length), and
  never goes down.
- **`pool.free(link)`** (`-> ()`): the link must be one of this pool's
  (`free takes a link into the pool it frees, …`) and live: a slot above
  the length traps (`bounds`) and a stale link traps (`stale`), so a
  double free through the same link traps at the second free. It is a
  truncation point of the pool for the roots pass (docs/roots.md §5): a
  reference into any of its slots may not be used after it, while links
  may (their generation says).
- **The plain form traps.** A dereference through a link (`cur = n`,
  `n.key`, `pool[link]`) checks the slot against the length (`check_lt`,
  `bounds`) and its generation against the link's (`eq`, `cbr`, `trap
  stale`). `pool[k]` by number checks that slot k is live (odd), since a
  number carries no generation. `stale` is an IR trap reason (docs/ir.md
  §2) with its own trap sites in `gyr size --traps` and `gyr test`'s
  verdicts (`trap stale at file:line`); it shares unwrap's
  reason code 7 in the reserved word (docs/avr.md §7).
- **The ? form is None.** An `Option` of a generational link
  (`?&<u8 in tree> Node`, `Some(link)`) is `Some` only while the link is
  not null, its slot is at most the length and of the link's generation:
  every reading of its tag (`if let Some`, `match`, `is_some`, `is_none`,
  `unwrap`, `unwrap_or`) makes that test (`glink_tag`, ir_lower.c: the
  slot less one, in bytes, against the length, then the generation
  byte against the link's; no `get_tag`). So doc.pdf's tree walks past a
  freed child as if the link were None, and a stale link copied anywhere
  (a local, a static, an image) stays None. The test asks the static the
  link's type names; a copy of a pool from `from_bytes` answers through
  indexing (`q[link]`, the plain form).
- **Byte images.** `to_bytes` and `from_bytes<Pool(T, N, gen)>` (§2):
  the length at most N (`Length`), then every slot 1 ..= len walked,
  where a generational link must be 0 only where `?` allows it (`Null`),
  and otherwise name a slot 1 ..= len and carry an odd generation, one
  push could have made (`Link`). The generation bytes are not tested: any
  value is a state (odd live, even free), and a stale link in the image
  stays stale in the copy.
- **Cost** (test/pools/size.sh): RAM, exactly one byte per slot plus one
  more byte per link stored in the slots (`Pool(Node, 8)` 33 bytes,
  `Pool(Node, 8, gen)` 57: 8 + 8 × 2); flash, the checks inlined at every
  dereference and every tag test (+730 bytes for doc.pdf's tree on the
  ATtiny85).

**Not in task 33**: a plain pool's `free` (it needs a free list the
plain layout has no room for: Phase 1's layout stays as it is);
iteration over live slots (neither pool has iteration); more than 255
generational slots; a `try_push` that returns an `Option` instead of
trapping when full.

## 6. Language support the module uses

### 6.1 Calls through a trait bound

doc.pdf: "Traits: static dispatch only; there is no dyn and no vtable."
Phase 1 has no `impl` (a reserved word): a type implements a trait by
having its methods, functions of its module whose first parameter is the
type (the same lookup as every method call). For a parameter of generic
type `R: Trait`:

- `r.read()` on a value of type R, `&R` or `&mut R` has the signature of
  `Trait`'s method `read`, with `self` the reference `&R`/`&mut R` its
  declaration says (`'R' is bounded by T, which has no method …`
  otherwise);
- a call that binds R to a struct or enum checks that it has a method for
  each method of the trait without a default (`X does not implement T,
  which 'R' needs: it has no method 'm'`);
- each instance lowers the call as a call of its own type's method:
  `std.bytes.next<Line, 32>` calls `read` of `Line`.

`hal.traits.UartRx` is doc.pdf's `trait UartRx { async fn read(&mut
self) -> u8 }`.

### 6.2 Value generics

doc.pdf sizes containers by constants (`Pool(T, N)`, `Spsc<Sample, 8>`,
`Framed(rx, max = 32)`). A generic parameter bounded by an integer type
is a value: `<N: usize>`.

- It sizes arrays in the signature and body, alone or in an expression of
  constants and other value parameters (`[u8; ..N + (N + 1) / 254 + 3]`).
  Two such arrays are one type when their lengths are the same expression
  as written (`2 * N` is not `N * 2`). A type parameter may not size one.
- In a body it is a constant of the instance (lowering makes it an
  immediate).
- A call gives it by an argument's array length (`frame(f.to_bytes())`:
  N = 13), by explicit arguments (`frame<13>(b)`, `Buf<u8, 4>`), or by name
  like a parameter (`bytes.Framed(rx, max = 32)`); the named form must be
  a constant, and it is not a parameter: later passes skip it.
- A struct may have them (`struct Frames<R, max: usize> { buf: [u8; ..max
  + 1], … }`); a function's own value parameter used as a struct's
  argument renames the struct's in the field types.
- Each value is its own instance, named with it: `std.bytes.frame<13>`.

An untyped array literal does not fix an element type by itself (`frame([1,
2])` is an error; give it a type).

## 7. Framing

**CRC-8**: polynomial 0x07, initial value 0, no reflection, no final XOR
(CRC-8/SMBUS; "123456789" gives 0xF4), by a 256-byte table in flash that
the comptime interpreter builds. The CRC of data followed by its CRC is 0.

**`frame(data)`**: the bytes of `data`, then its CRC-8, COBS-encoded, then
one zero byte, the delimiter. COBS: the bytes are cut at each zero into
runs; each run is written as a code byte, one more than its length,
followed by its bytes, and stands for the zero after it; a run of 254
non-zero bytes has code 0xFF and stands for no zero. So no zero byte is
left inside a frame. The result's capacity is the worst case for N bytes:
N + 1 bytes to encode, at most one code byte per 254 of them plus one,
and the delimiter. Sample (13 bytes) makes 16-byte frames.

**`Framed(rx, max = M)`** makes a `Frames<R, M>`: the reader and a buffer
`[u8; ..M + 1]` for a frame of up to M bytes and its CRC (doc.pdf calls the
type `Framed<R>`; Phase 1 cannot give a type and a function one name, and
keeps doc.pdf's call, so the type is `Frames`).

**`await framed.next()`** reads bytes until the next zero and decodes the
COBS runs into the buffer as they come; at the zero, the frame is good
when no run was cut short (the last code byte's bytes all came), it fit
the buffer, it has at least the CRC byte, and its CRC-8 checks. Then
`next` gives the frame's bytes without the CRC, a slice of the buffer,
valid until the next call. Otherwise the frame is dropped and decoding
starts again after the zero: that is the resynchronisation. A lone zero,
noise between frames, a frame cut by a lost byte, a frame too long, and a
corrupted frame are each one dropped frame; the frame after them is
delivered (test/bytes/stream.gyr). `next` keeps its state across its
awaits in the task's state (docs/async.md) and awaits nothing but
`rx.read()`: with a source that has its bytes, it completes without
suspending.

## 8. Limits and deviations

- `from_bytes` and `to_bytes` need fixed-size types; a varint inside a
  record, `[T]`, and the variable-mode enums are not in Phase 1.
- Links are 8 or 16 bits. `Pool(T, N)` is push-only: no `free`, no
  generation bytes, no iteration, statics only for `push` (§5.1);
  `Pool(T, N, gen)` frees, with at most 255 slots (§5.2).
- `from_bytes` copies; no borrow (§2). Its trapping form is
  `.expect(msg)` / `.unwrap()`, and the message is dropped on a part.
- `Framed`'s type is `Frames<R, max>` (§7).
- Inlining copies functions called once into their caller without
  sharing their stack slots, so a function that calls many verifiers can
  have a large frame (test/bytes splits its round trips over three
  programs for the ATtiny85's 512 bytes).
- The verifier of a struct with links, and `put_varint` with its 32-bit
  shifts, pass the default monomorphisation budget of 256 bytes on the
  ATtiny85 (docs/passes.md §3): the warning is right.

## 9. Tests

test/bytes (on the ATtiny85, in the simulator):

| case | what |
|---|---|
| `roundtrip.gyr` | doc.pdf's `Sample`, a struct with a byte-order field, an enum with payloads, bit fields and a bool, one with `Option` and `Result`: to_bytes then from_bytes is the value; bytes past the type are ignored; `Tag` for a bad enum tag, a bool of 2 and an Option tag of 2; `Length` for a length above the capacity; `Short` for a slice one byte short |
| `links.gyr` | a tree in one array with `?&<u16>` and `?&<u8>` links, forwards and backwards, and a ring of `&<u16>` links: round trips, the same bytes after one; `Link` for a link before the array, past its end, and between two elements; `Null` for a 0 in a `&<u16>` link |
| `varint.gyr` | every length boundary (0, 1, 127, 128, 16383, 16384, 2^21 − 1, 2^21, 2^28 − 1, 2^28, 2^32 − 1) with its length; 300 codes as 0xAC 0x02; a full buffer; `Varint` for an overlong and a 33-bit coding, `Short` for a cut one |
| `stream.gyr` | six framed Samples and a marker, one byte of the third frame changed, read on the micro executor with `await framed.next()`: Samples 0, 1, 3, 4, 5 arrive, then the marker |
| `pool.gyr` | doc.pdf's tree verbatim (`struct Node`, `static pool: Pool(Node, 64)`, `insert`): eight keys inserted, one twice; the length, the keys in order by following the links, the left depth; the pool is 257 bytes, its length the last |
| `pool_bytes.gyr` | the same tree in a `Pool(Node, 8)` (two images of the 64-slot pool do not fit the ATtiny85's RAM) through `pool.to_bytes()` and `from_bytes<Pool(Node, 8)>`: the same bytes, the same keys in order walking the copy by its links; `Length` for a length of 9, `Link` for a link to slot 7 of 6 and for links past a length cut to 1; a `Pool(Cell, 4)` whose `&<u8 in cells>` links may not be null: `Null` |
| `fuzz.gyr` | the fuzz program (below), run once with a fixed seed by `fuzz.run.sim` |

test/pools (`Pool(T, N, gen)`, §5.2, on the ATtiny85 in the simulator):

| case | what |
|---|---|
| `tree.gyr` | the plan's tree test: doc.pdf's tree in a `Pool(Node, 4, gen)`; 30 freed through the root's link, which then reads as None (`if let`); 40 appended, 60 reusing slot 2 (generation 3); the old link still None, the new one reads 60; the walk 40 50 60 70 |
| `stale.gyr` | the plain form: `pool[a]` after a free and a reuse traps (`stale`, code 7 in the reserved word, `k` never written); its golden is `gyr size --traps` |
| `plain.gyr`, `gen.gyr` | the same tree in `Pool(Node, 8)` and `Pool(Node, 8, gen)`: per-static tables 33 and 57 bytes, both trees right; `size.sh` (in test/run.sh) holds the difference to N + N × 2 bytes of RAM, the other statics equal, no stale site in plain.gyr |
| `bytes.gyr` | the image: slots, generations, length; a copy by `from_bytes` with the same bytes; `Length`, `Link` for slot 4 of 3, for slot 0 and for an even generation, `Null` |

and test/testing/pools.gyr (`gyr test`: the ? form None passes; a stale
dereference, a double free, a full pool trap at their lines),
std/collections/tests/pool.gyr (`gyr test std`: plain links, the freed
child None, reuse, first free slot first, the 128-reuse wrap),
test/ir/pool_gen (the IR: push's scan, the generation compare, the ?
form's tag), test/roots/err_pool_gen_free, and test/types (`ok_pool_gen_*`
and `err_pool_gen_*`, `err_pool_free_*`: mixing links of the two kinds,
using the ? form as a link, free on a plain pool, 300 slots, the flag,
free through another pool's link), and test/types (`ok_fixed_point`, `ok_value_generic`, `ok_trait_bound_call`,
`ok_to_bytes`, `ok_link_field`, `ok_pool_tree` and an `err_` case for each), test/ir/bytes
(the IR of all of it), test/sim/err_script_mem.

**The fuzz.** `test/fuzz_bytes.sh [SECONDS]` (default 60; a CI job of its
own) builds `test/bytes/fuzz.gyr` for the ATtiny85 with the write hook's
side table (`--debug`), as an image for the simulator (`--sim`: its
`main` returns at the end of its rounds, docs/avr.md §3), and runs the image in `gyr sim` again and again
until the time is up, each run with three new random seed bytes that the
script writes into GPIOR0..2 at time 0 (`at 0us: mem 0x31 a b c`,
docs/sim.md §9.1). The program seeds xorshift32 with them and runs 24
rounds; each round

- feeds `from_bytes<Sample>` a slice of 0 to 20 bytes, random or a good
  Sample's bytes with one byte changed, and checks the result against the
  rule for Sample: `Ok` exactly when there are at least 13 bytes and the
  length byte is at most 8, and then `node.len() <= 8` and `to_bytes()`
  is the first 13 bytes; `Short` exactly when there are fewer than 13;
  `Length` otherwise;
- reads, with `bytes.Framed`, a stream of random bytes (an eighth of them
  zeros) with up to three good frames of random Samples put in after a
  zero, then a zero and a marker frame; checks every frame delivered as
  above and that it has at most 32 bytes, that the good frames put in
  arrive in order, and that the marker arrives.

A run passes when main returns (`expect stop break`) with `fails` 0, no
watchdog reset (a trap), within 10 s of simulated time (no hang), and
without a simulator error (a write-hook hit is one), so `gyr sim` exits
0; the first failing seed's script is kept in
`build-fuzz-bytes/fuzz-failures/` and printed, and the script exits 1.
`SEED=a,b,c` runs one seed. The suite runs the same program once with
the seed 0x12 0x34 0x56 (`fuzz.run.sim`), and test/sim_corpus.sh runs it
for 20 ms with the seed 0.
