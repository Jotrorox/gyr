# Variable-mode enums — the specification of `E..`

This file is the spec of the variable mode of Gyr's tagged union (Phase
2, task 31): where `E..` may appear, its layout, sequential arrays,
references into payloads, what `match` binds, the roots, the data-stack
bounds, the IR's `next_variant` and how the backends run it, and the byte
image `to_bytes`/`from_bytes` give it. The code is in `src/types.c` (the
type, its layout and checks, `--layout`), `src/check.c` (the rules of
§3–§5), `src/roots.c` (§6), `src/stacks.c` (§7), `src/ir_lower.c` (§8,
§9) and `src/ir.c` (the instruction). docs/ir.md, docs/roots.md,
docs/stacks.md and docs/bytes.md point here. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

doc.pdf, "Tagged unions, two modes": "enum Shape { Circle { r: q<8,8> },
Rect { w, h }, Dot } as Shape (fixed) or Shape.. (variable). Fixed mode
stores a tag plus room for the largest payload and can be indexed and
overwritten. Variable mode stores each value at the size of its variant;
an array of them is sequential, a value never changes variant, and
references may point into a payload." From Goose: "Variable-sized enums
(Shape..) … Ideal for message logs and flash tables on parts. Fixed mode
stays the default because registers and task states must be
overwritable"; "arrays of variable-size elements are iterated, not
indexed; a fixed-mode enum cannot be pointed into and a variable-mode one
cannot be overwritten, chosen per container"; "An array of variable-size
elements is sequential, not indexed; std.collections ships the
index-array helper"; and, under truncation points, "That is what keeps a
reference into a variable-mode enum payload from reading another
variant's bytes after a shrink and regrow."

## 1. The type

`E..` is the variable mode of the enum `E` (`Shape..`, and of a generic
one, `Val<u16>..`): the same declaration, the same variants and tags, a
different layout (§2). It is a type of its own (`Shape..` is not
`Shape`; the type checker keeps it as the enum type flagged `ENUM_VAR`,
`t_varmode`), and it may appear in exactly two places:

- as the **element of a sequential array**: `[E..; ..N]` (a capacity of
  N bytes), `[E..; >..]` and `[E..; >..<]` (on a data stack), and `[E..]`
  behind a reference, `&[E..]`, a slice;
- as the **target of a reference**: `&E..`, `&mut E..`, `&ram E..`,
  `?&E..`, inside an `Option`, a struct field, an array (`[&E..; ..8]`,
  an index array, §4).

Anywhere else — a local, a parameter, a result, a static, a struct field,
a payload, a generic argument — it is an error: "Shape.. has no size of
its own: a variable-mode value lives in a sequential array ([Shape..;
..N], [Shape..; >..]) and is reached by reference (&Shape..)". A fixed
array `[E..; N]` is refused: "an array of Shape.. is sequential: its
capacity is in bytes, as in [Shape..; ..N] or [Shape..; >..]". `..` after
anything but an enum: "'..' makes the variable mode of an enum, and u8 is
not one". A generic parameter cannot be inferred as `E..` (its body
would index and copy it): "a generic parameter cannot stand for the
variable mode Shape..: write the function for Shape..".

## 2. Layout

A value of `E..` is its **tag**, one byte (the variant's declared value,
the same as the fixed mode's), followed by **exactly its variant's
payload**, the fields one after another with no padding and alignment 1:
the same bytes on every target, which is also its byte image (§9). The
variant's size is 1 plus its payload's; the type's size is the largest
variant's (what a push that does not write a variant out reserves, §7),
its alignment 1, and it is variable-size (`varsize`). `type_variant` of
an `E..` gives a tag of 1 byte, the payload at offset 1 and the packed
field offsets, so `get_tag` and `payload` in the IR, and both backends,
read it with no code of their own; `type_variant_size(e, k)` is variant
k's bytes.

The rules, checked once per `E..` type the program names (after each
stage of the type checker, at its first use):

- every tag fits a byte: "Big.. stores its tag in one byte, and Big.C has
  the value 300";
- every payload field has a byte image of fixed size (docs/bytes.md §2,
  `wire_why`) and is no link: "Shape.. stores each payload as its bytes,
  and field 'p' of Shape.Ptr (&u8) cannot be: a plain reference is an
  address, not bytes" (a `usize`, a varint, a struct with padding, a
  relative link: "a payload of the variable mode holds bytes, not links").

The packed-shapes case (`test/enums/packed*.gyr`), doc.pdf's `Shape` with
the Goose README's 8-byte fields (`q<32,32>`, its `f64` without an FPU):

```
enum Shape { Circle { r: q<32,32> }, Rect { w: q<32,32>, h: q<32,32> }, Dot }
```

On the ATmega328P (alignment 1) the fixed mode is 17 bytes a value, the
variable mode 9, 17 and 1: the three shapes take 27 bytes, not 51.

`gyr check --layout` prints, after an enum the program uses in variable
mode, its variants' sizes:

```
enum Shape: size 17, align 1, tag 1
    0  Circle: payload 8
    1  Rect: payload 16
    2  Dot
enum Shape..: variable size 1 to 17, align 1, tag 1
    0  Circle: 9 bytes
    1  Rect: 17 bytes
    2  Dot: 1 byte
```

## 3. Sequential arrays

An array of `E..` is **sequential**: its elements one after another, each
at its variant's size, and its length counts **bytes**.

| form | where | laid out |
|---|---|---|
| `[E..; ..N]` | anywhere a `[T; ..N]` may be: a local, a static, a struct field, flash | exactly as `[u8; ..N]`: the byte length (1 byte when N ≤ 255, else 2), then N bytes |
| `[E..; >..]`, `[E..; >..<]` | a local on a data stack (docs/stacks.md §2) | the u16 byte length, then the bytes |
| `&[E..]` | a parameter | a slice: the first element's address and the byte length |

Borrowed, every sequential array coerces to `&[E..]`, as the array family
does to `&[T]`.

- **`push(v)`** on `[E..; ..N]`, `[E..; >..]`, `[E..; >..<]`: `v` is a
  value of the fixed mode `E`. When `v` writes a variant out (`E.V { … }`,
  `E.V(…)`, `E.V`), that variant is built in place after the last
  element; any other `E` (a variable, a call) is tested by its tag and
  its variant copied in, field by field. On `[E..; ..N]` it gives
  `Option<()>`: `None` when the variant does not fit the bytes left, and
  nothing is written. On a growing array it gives `()` (the data stack's
  checks, §7).
- **`clear()`** on `[E..; ..N]` and `[E..; >..<]`: the byte length to 0; a
  truncation point (§6).
- **`is_empty()`**, **`byte_len()`** (the bytes in use, a `usize`),
  **`to_bytes()`** on `[E..; ..N]` (§9).
- **Iteration**, `for s in xs`, `for s in &xs`, `for s in &mut xs`, yields
  a reference to each element in turn (§4).
- **`len()`** is refused: "a sequential array of Shape.. counts bytes, not
  elements: count them in a for loop, or take byte_len()" (also `.len`).
- **`pop()`** is refused: "a sequential array cannot pop: the size of its
  last element is not stored; clear() it, or keep the fixed mode, [Shape;
  ..N]". The memory format is the wire format (§9), so no trailing size
  is kept to find the last element; a queue of variable-size records is
  a grow-shrink array emptied with `clear()`.
- **Indexing** `xs[i]` (and slicing) is a type error that says what to
  do instead (doc.pdf: "iterated, not indexed"): "cannot index [Shape..;
  ..64]: a sequential array's elements differ in size, so it is iterated,
  not indexed; build an index array of references while iterating (var
  idx: [&Shape..; ..N] = []; for s in &shapes { idx.push(s) }) and index
  that". The suggestion is a program that type-checks and runs
  (`test/enums/index_array.gyr`): the index array holds `&E..` references,
  `idx[i]` is one, and `match idx[i]` reads and edits the element (§5).
  doc.pdf's std.collections helper is this pattern; no library type is
  needed for it.
- **Literals**: a local's initial value `[E.A { … }, E.B, …]` writes each
  variant in turn (every element must write its variant out: "an element
  of a sequential array's literal is a variant written out (as in
  Shape.Circle); push other values"); for `[E..; ..N]` the bytes are
  counted at compile time: "the elements take 30 bytes but [Shape..; ..27]
  holds at most 27". A static or a constant starts empty: `= []` (zero
  bytes, its length 0); anything else: "a static or constant sequential
  array starts empty ([]) and is filled at run time".
- Other methods: "[Shape..; ..8] has no method 'sort' (a sequential array
  has push, clear, is_empty, byte_len and to_bytes, and is iterated)".

## 4. References and iteration

A `&E..` points at an element's tag. Iteration gives one per element:
`&ram E..` for `for s in xs` and `for s in &xs`, `&mut ram E..` for `for s
in &mut xs` (xs a `var`, or a `&mut` reference), the space of the array's
reference for a parameter. A `for` loop takes the byte length once, so
pushing onto the array it walks (a growing one) is allowed and the loop
sees the elements it started with (as docs/stacks.md §2).

A reference is a plain reference: passed to a function (`fn area(s:
&Shape..) -> i64`), stored in a local or an index array (`[&Shape..;
..8]`), compared with nothing. The value it points at has no operators
("a variable-mode value has no operators: match it") and no copy of
itself: it is read by `match`.

## 5. `match`: payload fields in place

`match s` on a `&E..` or `&mut E..` (and `if let`, and a pattern nested
in `Some(…)`) takes variant patterns as on the fixed mode; coverage is
checked the same way. **A name bound to a payload field is the field
itself** (binding by reference): reading it reads the payload, and
through a `&mut E..` assigning it (`r = 5`, `r += 1`, `p.x = 1` for a
struct field) writes the payload in place. Its type is the field's type
(`r: q<32,32>`, not a reference). Through a `&` it cannot be written:
"cannot assign to payload field 'r': it is reached through a & reference;
match on a &mut". A name inside a nested pattern (a tuple in a payload)
is a copy, as on the fixed mode.

```
for s in &mut shapes {
    match s {
        Shape.Circle { r } => { r += 1 }        // the circle's bytes change
        Shape.Rect { w, h } => { w = h }
        Shape.Dot => {}
    }
}
```

**A value never changes variant.** Assigning a whole value through a
`&mut E..` is an error: "a variable-mode value never changes variant:
write its payload fields in place (match s { Shape.V { f } => f = … })".
(Rebinding a `var s: &Shape..` local to another reference is allowed.)

**Borrowing a payload field.** A payload is packed, so a field of a type
whose alignment is above 1 may sit at an odd address, which an ARMv6-M
load faults on. A payload name is used in place (the IR reads and writes
it byte by byte where its alignment is not known, docs/thumb.md §6.2), and
`&r` / `&mut r` (and `&r.f`, `&r[i]`) is allowed only when its type has
alignment 1 on every target (`u8`, `i8`, `bool`, `bits(u8)`, arrays of
those, `wire` and `packed` structs, tuples and enums of those) and the
value is reached through a reference into ram — also when a method call
would borrow it as its receiver (`v.total()` for `fn total(w: &V)`):
"cannot borrow payload
field 'r' (q<32,32>): a payload is packed, so it may be unaligned; copy it
out, or give the field a type of alignment 1"; "cannot borrow payload
field 'r': it is reached through a reference that names no ram; copy it
out". A `&E..` itself has alignment 1, so passing references to elements
around is always safe.

## 6. Roots

The array, not the element, is the root (docs/roots.md §1, §5): the
references iteration yields are interior references rooted at the array
(as `&a[i]`), and a payload name holds the reference it was matched
through, so reading or writing it is a use of that reference. So
`clear()` on a `[E..; ..N]` or `[E..; >..<]` is a truncation point that
ends them all, conservatively: no element reference, index-array entry
or payload name rooted at the array is used after it (T1), a loop over
the array may not clear it (T2), and the shrink-and-regrow case — a
reference kept across `clear()` and a new push of another variant, which
would read the new variant's bytes as the old one's — is the T1 error
(`test/roots/err_varmode_regrow.gyr`, `err_varmode_payload.gyr`,
`err_varmode_loop.gyr`). Growth never moves memory, so pushes end nothing
(`ok_varmode_grow.gyr`). Nothing else changed in root inference: the
pass's state is per location as before, a payload name is a local whose
roots are its reference's (`alias_locs`, roots.c).

## 7. Data stacks

A growing sequential array lives on a data stack like any growing array
(docs/stacks.md §11), counted in bytes:

- a push adds the bytes of the variant it writes out, or the largest
  variant's when it does not write one out (`push_units`, stacks.c);
- a literal initial value adds its variants' bytes;
- `max = N` bounds the **bytes**: a push that is not proven within it
  compares the length with N − its variant's size (`check_le … stack`;
  a variant larger than N, `check_lt len, 0`);
- the array's part of its stack is its padding, its 2-byte length and its
  bound in bytes (element stride 1);
- `gyr size --stacks` prints the element column as the variants' sizes
  (`elem 1-17`) and the bound in bytes (`27 (counted)` for the three
  shapes).

A push onto a checked stack compares the new top with the stack's limit
(as §7 of docs/stacks.md), the variant's size added: one compare per
push, whatever the variant.

## 8. The IR

A sequential array keeps its own type in the IR (`[Shape..; ..64]`, a
growing one the `[Shape..; ..65535]` it is laid out as, a slice
`&[Shape..]`): its layout is the byte array's, so `len`, `memcpy`,
slots, statics, struct fields and copies need nothing new; its element 0
(`elem p, 0`) is a `&S Shape..`. Everything at a byte offset goes through
its **bytes view**, the same address `cast` to `&S [u8; ..N]`:

- a **push** of variant k: `len`, then on `[E..; ..N]` `le len, N − size`
  and a branch (the `Option<()>`), on a data stack the max compare, the
  new top and its limit compare and its store (docs/stacks.md §7), then
  `elem` of the view at the length, `cast` to `&ram E..`, the variant
  built there (`set_tag`, each field through `payload`), `set_len len +
  size`; a push of a value that is not written out evaluates it into a
  temporary of the fixed mode, `get_tag`, and branches to one such push
  per variant (the last variant takes what remains, so no trap);
- a **literal**: each variant at its constant offset, one `set_len`;
- a **for** loop: the byte length, the first element (`elem p, 0`), the
  end as an address (`cast` to `usize`, `add`), and a loop that compares
  the element's address with the end, binds the pattern to the reference,
  runs the body and steps with **`next_variant`**;
- a **match**: `get_tag` and `payload` on the `&S E..` (packed offsets
  from `type_variant`); a payload name is a binding in memory at its
  `payload` address (no copy);
- `clear` is `set_len 0`, `byte_len` `len`, `is_empty` `eq len, 0`.

| opcode | dump | meaning |
|---|---|---|
| `next_variant` | `%d: &S E.. = next_variant.S p` | the address of the element after the one at `p: &S E..`: `p` plus the size of the variant whose tag is at `p`; `%d` has `p`'s type |

The verifier requires `p` to be a reference to an `E..` in the space the
instruction names and `%d` to have `p`'s type. The whole-program passes
treat it as a read of memory that derives an address (opt.c: pure unless
`io`; async.c: a plain use of its operand, whose slot the result points
into); `test/ir/varmode.gyr` shows it.

**The backends.** Both see `next_variant` as what it stands for, rewritten
by `ir_select_variants` (ir_lower.c) after the passes and before each
backend runs (driver.c), so neither backend has code of its own for it:

```
%u: usize = cast %p
%t: u8 = get_tag.S %p
%i: usize = cast %t
%g: &flash [u8; K] = global @Shape..sizes
%e: &flash u8 = elem %g, %i
%s: u8 = load.flash %e
%z: usize = cast %s
%q: usize = add %u, %z
%d: &S Shape.. = cast %q
```

`@E..sizes` is a flash table, one per enum, one entry per tag value up to
the largest (0 for a value no variant has), a `u8` or, when a variant
passes 255 bytes, a `u16`; three bytes for `Shape`. When all variants
have one size (an enum without payloads: one byte each) there is no
table: `add %u, size`. A table read is constant time, so `gyr timing`
counts `next_variant` exactly; a loop over a sequential array has no
constant trip count, so it is unbounded like any loop over a length
(docs/stack.md).

## 9. Byte images

The memory format is the wire format: a sequential array's bytes are its
byte image, the same on every target.

- **`xs.to_bytes()`** on a `[E..; ..N]`: `[u8; size]`, its length prefix
  and N bytes (docs/bytes.md §2). A `[E..; ..N]` field of a wire struct is
  in the struct's image.
- **`bytes.from_bytes<[E..; ..N]>(data)`** (and a struct holding one)
  verifies before the bytes become a value: the length against N
  (`Length`), then element by element from offset 0: the tag names a
  variant (else `Tag`), the variant ends within the length (else `Length`:
  a truncated final element), its payload is walked as any value's (a
  `bool` 0 or 1, a nested enum's tag: `Tag`), and the next element starts
  where it ended; the walk ends exactly at the length. The verifier is
  `fb_seq` in `synth_from_bytes` (ir_lower.c), a loop with one branch per
  variant; it steps by each variant's constant size, so it has no
  `next_variant`. `std/bytes/tests/bytes.gyr` checks a round trip, an
  invalid tag, an invalid `bool` in a payload, a truncated final element
  and a length above N on the ATtiny85 and the RP2040 (`gyr test std`).
- A single `&E..` has no byte image ("Shape.. has no fixed size"): an
  element's bytes are the array's.

## 10. Tests

`test/enums/` (its gyr.toml: the ATmega328P, `[memory] data = "1 KB"`;
`test/enums/run.sh`, `enums:sim` in test/run.sh, runs every program with
`fn main` in the simulator on the ATmega328P, the RP2040 and the RP2350
with the write hook on, as test/stacks does: 24 runs, the same results on
the three; the payloads are read and written byte by byte at whatever
address they fall, so the M33's unaligned word access is not relied on): the packed shapes (`packed.gyr`: `gyr size
--stacks`, 27 bytes counted; `packed_layout.gyr`: `--layout`, 9, 17 and 1;
`packed_size.gyr`: `gyr size`, the three shapes in a 28-byte static against
51 for `[Shape; 3]`), the in-place payload edit through `match` (`edit.gyr`),
the index array (`index_array.gyr`), pushes of values that are not
written out and a grow-shrink log (`log.gyr`), a struct field, a slice
parameter, a generic enum and an enum without payloads (`forms.gyr`),
`max =` in bytes (`max.gyr`), a walk across awaits in a task (`async.gyr`, `gyr size --tasks`), the indexing error with its suggestion
(`err_index.gyr`) and the other errors of §1–§5 (`err_*.gyr`); the type
rules in `test/types/ok_varmode_*.gyr` and `err_varmode_*.gyr`; the roots in
`test/roots/*varmode*`; the IR in `test/ir/varmode.gyr`; `from_bytes` in
`std/bytes/tests/bytes.gyr`.

## 11. Limits and deviations

- `TYPES_MAX_VARENUMS` (64) variable-mode enum types per program; tags
  are one byte (256 variants).
- `pop()` is refused (§3), not emulated by a walk from the start.
- A static or constant sequential array starts empty: flash tables of
  variable-size records are built by a program at run time, or come in
  as bytes through `from_bytes`.
- A payload field is borrowed only at alignment 1 (§5); a payload name is
  otherwise used in place.
- `match` reads the tag once per arm it tries, as on the fixed mode.
