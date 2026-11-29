# std.collections — the specification of the containers

This file is the spec of `std/collections/` (Ring, BitSet, the vector
functions, the heap, the map) and of the language support they rest on
(§8). The code follows this file; when they disagree, the code is wrong or
this file is changed first, in the same commit.

doc.pdf lists the module as "collections/ Ring, BitSet, Pool, Soa(T),
index arrays over sequential arrays (0)", and its memory model has no heap
allocator: a program has its call stack, static data and data stacks
(docs/stacks.md). So a container here is one of two kinds:

- **fixed**: a struct with an array of N slots, which needs nothing but
  RAM and works on every tier, in a static or a local: `Ring<T, N>` (§3),
  `BitSet<N>` (§4), and the built-in `Pool(T, N)` (docs/bytes.md §5.1);
- **growing**: the caller's own growing array on a data stack (`[T; >..]`,
  `[T; >..<]`, docs/stacks.md §2), with functions that work on it in
  place: the vector functions (§5), the heap (§6) and the map (§7). A
  growing array cannot be a field, a static or a copy (docs/stacks.md §2),
  so there is no vector or map *type*; the array is the container, and its
  memory comes back at the end of its scope, in one store. These need a
  part with `CAPS.datastacks` or a host.

Index arrays over sequential arrays need no library type (docs/enums.md
§5: an array of `&E..` built while iterating). `Soa(T)`, a struct of
arrays made from a struct, needs a type function that makes a struct, which
the language does not have yet; it is not here.

| module | use | needs |
|---|---|---|
| `std.collections.ring` | `use std.collections.ring.Ring` | nothing (Tier 0) |
| `std.collections.bitset` | `use std.collections.bitset.BitSet` | nothing (Tier 0) |
| `std.collections.vec` | `use std.collections.vec`, `vec.insert(&mut xs, i, v)` | a growing array |
| `std.collections.heap` | `use std.collections.heap`, `heap.push(&mut q, v, before)` | a growing array |
| `std.collections.map` | `use std.collections.map`, `map.insert(&mut m, k, v)` | a growing array |

Each module is its own, because a method is a function of its type's
module and names may not repeat in one (`len` is Ring's and BitSet's).
Ring and BitSet are called as methods (`r.push_back(v)`); the functions
over growing arrays are called through their module, since the array's
type is the language's.

## 1. Code size

Every container is generic, so each element type (and each N) is an
instance of its own. The bodies keep instances small: what does not
depend on the element is a plain function (BitSet's count and search take
`&[u32]`), and the large, cold parts of an instance are out of line
(`#[noinline]`: the map's growth, its insertion and its removal, in
pieces), so that each instance stays within the default monomorphisation
budget (`[build] mono_budget`, 256 bytes, docs/passes.md §3) on the
Cortex-M and RV32 parts the tests run on. An order given as a block
(`{ a, b => a < b }`) is expanded where the call is (docs/ir.md §4): a
sort is the loop written out with the comparison in it, and costs its
bytes at each call; a named function given as the order is called.

## 2. `#[empty]` and `T.new()`

A fixed container is made empty by `T.new()`, the convention of `Pool.new()`
and `Spsc.new()`: `static var rx: Ring<u8, 64> = Ring.new()`, `var s:
BitSet<300> = BitSet.new()`. A struct of the standard library declared
`#[empty]` says that all of its bytes zero is its empty value, so:

- **the type checker** takes `T.new()` with no arguments for a `#[empty]`
  struct T, as for a `#[sync]` one (docs/exec.md §14.7): its type comes
  from where it goes (`T.new() takes its type from where it goes, as in
  static s: T<…> = T.new()` otherwise);
- **a static** initialised by it is zero-filled (its image is zeros);
- **a local** initialised by it is a `fill` of its bytes, seen as `[u8;
  size]`, with 0 (`test/ir/empty_new.gyr`).

Unlike `#[sync]`, `#[empty]` changes nothing else: a static is written
only when it is `static var`. A container whose zero would be read as a
value must not be `#[empty]`: Ring never reads a slot outside its queue,
BitSet's zero is the empty set. Outside the standard library the
attribute is an error ("#[empty] is for the standard library's
containers; this item is not in it", `test/resolve/attributes.gyr`); it
takes no arguments.

## 3. `Ring<T, N>`

`std/collections/ring/ring.gyr`. A double-ended queue of at most N values
in `[T; N]`, with the slot of the front (`head`) and the count (`len`),
both `usize`. The i-th value from the front is in slot `head + i`, less N
when that is N or more; nothing moves.

| function | |
|---|---|
| `push_back(v) -> bool`, `push_front(v) -> bool` | false when full (v is not stored) |
| `push_over(v) -> Option<T>` | push_back, and when full the front value is dropped first and returned: a log of the last N |
| `pop_front()`, `pop_back() -> Option<T>` | |
| `get(i)`, `front()`, `back() -> Option<T>` | a copy |
| `at(i) -> &mut T` | in place; i ≥ len is a trap (an `assert`) |
| `len()`, `is_empty()`, `is_full()`, `capacity()` | capacity is N |
| `clear()`, `skip(n)` | skip drops the n front values (all, when fewer) |
| `each() { v => … }` | front to back |

`std/collections/ring/tests` run on the ATtiny85 (Tier 0).

## 4. `BitSet<N>`

`std/collections/bitset/bitset.gyr`. The numbers 0 .. N − 1 in `[u32; (N
+ 31) / 32]` (a value generic's expression sizes the array, docs/bytes.md
§6.2); bit i % 32 of word i / 32. A number ≥ N is a trap (an `assert`), so
the bits past N in the last word stay clear and the counts are exact.

| function | |
|---|---|
| `insert(i) -> bool`, `remove(i) -> bool` | whether it changed the set |
| `toggle(i) -> bool` | whether i is in the set now |
| `set(i, on)`, `contains(i)` | |
| `len()`, `is_empty()`, `capacity()`, `clear()` | |
| `next(start) -> Option<usize>` | the smallest member ≥ start |
| `each() { i => … }` | smallest first |
| `union_with(&o)`, `intersect_with(&o)`, `difference_with(&o)`, `is_subset(&o)` | another `BitSet<N>` |

`std/collections/bitset/tests` run on the ATtiny85.

## 5. The vector functions

`std/collections/vec/vec.gyr`. The vector is the growing array; these are
what it does beyond `push`, `pop`, `extend`, `clear`, `len` and indexing.
A function that grows takes `&mut [T; >..]`, which a `[T; >..<]` also
gives (§8.4); one that shrinks takes `&mut [T; >..<]`, and pops (a
truncation point, docs/stacks.md §2). One that rearranges or reads takes a
slice, `&mut [T]` or `&[T]`, so it works on any array.

| function | takes | |
|---|---|---|
| `insert(xs, i, v)` | `[T; >..]` | xs[i..] one up; i == len appends, i > len is a trap |
| `append(xs, s)` | `[T; >..]` | each element of s |
| `remove(xs, i) -> T` | `[T; >..<]` | xs[i + 1..] one down: O(len − i) |
| `swap_remove(xs, i) -> T` | `[T; >..<]` | the last into its place: O(1) |
| `truncate(xs, n)` | `[T; >..<]` | the first n |
| `retain(xs) { x => … }` | `[T; >..<]` | in order, in place |
| `dedup(xs)` | `[T; >..<]` | drops an element equal (`==`) to the one before |
| `swap`, `reverse`, `rotate_left(xs, k)`, `fill(xs, v)` | `&mut [T]` | rotate by three reversals |
| `sort(xs) { a, b => … }` | `&mut [T]` | heapsort: in place, no memory, O(n log n), not stable |
| `is_sorted(xs) { a, b => … }` | `&[T]` | |
| `index_of(xs, v)`, `contains(xs, v)` | `&[T]` | by `==` |
| `partition_point(xs) { x => … }` | `&[T]` | binary search: how many come first |
| `search(xs, v) { a, b => … }` | `&[T]` | binary search in a sorted xs: `Some(index)` |

An **order** `before(a, b)` says whether a goes before b; `<` on numbers
gives ascending order. `<` is not defined on a generic T, so an order is
always given; `==` is (`dedup`, `index_of`, `contains`). A block cannot be
given where the parser reads a condition (`while let … = f(x) { … }`):
give a named function there.

## 6. The heap

`std/collections/heap/heap.gyr`. A binary heap in the caller's growing
array, the element that goes before every other (by the order given to
each call) at index 0: `push(h, v, before)` on `[T; >..]`, sifting up;
`pop(h, before) -> Option<T>` on `[T; >..<]`, the last element to the root
and sifting down; `peek(h)`. Each is O(log n). The order must be the same
at every call of one heap; a named function says it once.

## 7. The map

`std/collections/map/map.gyr`. A hash map in the caller's growing array of
`map.Slot<K, V>`:

```
var counts: [map.Slot<&[u8], u32>; >..] = []
let c = map.entry(&mut counts, word, 0)
c += 1
for e in map.entries(&counts) { … e.key … e.val … }
```

`Slot<K, V>` has the public fields `key` and `val`, and two of the map's
own: `hash` (the key's hash, its low 32 bits) and `idx`.

### 7.1 Keys

A key is an integer of a fixed width (not a varint, an endian integer or
a fixed-point one), a bool, or a byte string `&[u8]`. The public functions
bound K by `map.Key`, a trait with no methods that the type checker knows
(those types have no methods of their own to implement one with): a call
with any other key is an error at the call (`test/collections/
err_map_key.gyr`):

    error: Point cannot be a map's key: a key is an integer, a bool or a byte string (&[u8]); pack a key of several fields into an integer (docs/collections.md §7.1)

An integer key (as a u64, sign-extended) is hashed by a multiply-xorshift
mix and compared by its value; a byte string is hashed by `std.str.hash`
and compared by its bytes (`std.str.eq`). Which of the two an instance
does is folded at compile time (§8.5). A byte-string key is the caller's
slice: the map keeps the reference, and root inference holds the bytes to
outliving the map (the text is declared before the map).

### 7.2 The table

With L = `m.len()` slots, an inserted-into map has L = C + 1 with C a
power of two, at least 8; a map never inserted into has L = 0.

- **The entries** are dense in slots 0 .. len − 1: their `key`, `val` and
  `hash`. So `entries(m)` is the slice `&m[0..len]`, and an entry's number
  indexes it. Their order is the order of insertion until the first
  remove.
- **The index** is the `idx` fields of slots 0 .. C − 1: open addressing
  with linear probing from `hash & (C − 1)`; 0 is empty, i + 1 names entry
  i. A probe compares the hash first, then the key.
- **The header** is slot C: its `idx` is len.

len stays at most 3/4 of C. The first insert pushes 9 slots (C = 8); an
insert past 3/4 pushes C more (copies of slot 0), so the old header
becomes an index slot and slot 2C the header, and builds the index again
from the entries' hashes (no key is hashed again). The array grows in
place, so **a reference into it stays good while it grows**: `entry`'s
reference survives later inserts (`counts_in_place`). It never shrinks
and is never popped, so no map operation is a truncation point; its
memory comes back at the end of its scope.

### 7.3 Operations

| function | |
|---|---|
| `insert(m, k, v) -> Option<V>` | the old value, if k was there |
| `entry(m, k, v) -> &mut V` | k's value, v put in first when k is not there |
| `get(m, k) -> Option<V>`, `contains(m, k)` | |
| `find(m, k) -> Option<usize>` | k's entry's number |
| `remove(m, k) -> Option<V>` | |
| `len(m)`, `is_empty(m)`, `clear(m)` | clear keeps the slots |
| `entries(m) -> &[Slot<K, V>]` | |

**remove** clears k's index slot by backward shift: each later index slot
of the run whose entry may sit at the hole (its home is no further on
than the hole, counting back from where it is, modulo C) moves into the
hole, and the hole moves up, until an empty slot ends the run; so there
are no tombstones and a lookup's probe stays as short as an insert left
it. Then the last entry moves into the removed entry's place (its index
slot, found by its hash, is renamed), so the entries stay dense; a
reference from `entry` is good until the next remove. The test
`against_a_table` checks 3000 random inserts and removes over 400 keys
against a plain table.

## 8. Language support the module uses

### 8.1 A generic struct's literal

A literal of a generic struct takes its type from where it goes (`let s:
Slot<u8, u16> = Slot { … }`), from arguments written after its name
(`Slot<u8, u16> { … }`: the parser takes `Name<…> {` as a literal when the
name has an upper-case initial and a brace may follow), or else from its
fields' values: each field whose declared type mentions a parameter
unifies that type with its value's, as a call's arguments settle a
function's parameters (`struct_lit_infer` in `src/check.c`). Each value is
checked once. A parameter that no value settles, because only an integer
literal stands for it, is an error:

    error: cannot tell V of Slot from this literal's fields: write its arguments (Slot<…> { … }) or give the value a type

Before, such a literal was given the struct with unknown arguments, so
its fields had no type, and a literal passed for a generic parameter
(`add(&mut m, Slot { key: 3, val: -9 })`) lowered without the stores of
its values: the callee read zeros (`test/ir/struct_lit_generic.gyr`,
`test/types/ok_struct_lit_infer.gyr`, `err_struct_lit_infer.gyr`).

### 8.2 `#[empty]`

§2.

### 8.3 Compound assignment through a reference

`r = v` for `r: &mut T` and a `v` of type T stores through r; `r += v`
(and every compound operator) now does the same, where it was refused as
an assignment to the binding: `let c = map.entry(&mut m, k, 0); c += 1`.
Through a shared reference it is an error, "cannot write through &u32: it
is a shared reference; take a &mut u32" (`test/types/
ok_compound_through_ref.gyr`, `err_compound_through_shared_ref.gyr`). There
is no `*` operator: a reference reads as its target.

### 8.4 A grow-shrink array as a grow-only one

A borrowed `[T; >..<]` is also a `&[T; >..]` (and `&mut` likewise): the
two are laid out alike, and a function that takes a grow-only array only
pushes, which a grow-shrink array allows; the data stacks pass resolves
the argument to the caller's array as for any push through a parameter
(docs/stacks.md §3.1). The other way is refused: a grow-only array is never
popped (`test/types/ok_grow_shrink_as_grow.gyr`,
`err_grow_as_grow_shrink.gyr`).

### 8.5 The map's built-ins

`std.collections.map` declares four `#[intrinsic]` functions that the
lowering knows (`src/ir_lower.c`), with the module checked:

- `key_str<K>() -> bool`, folded like `sync.word_sized<T>()` (docs/cores.md
  §4): whether K is `&[u8]`. `if key_str<K>() { … } else { … }` lowers only
  the branch K takes, so the integer branch never sees a byte string and
  the other way round;
- `key_bits<K>(k) -> u64`: an integer or bool key as a u64, a cast (an
  error naming the type for any other, after the Key bound has refused it
  at the call);
- `key_bytes<K>(k) -> &[u8]`: a byte-string key as it is.

## 9. Tests

`gyr test std` runs `std/collections/ring/tests` and `bitset/tests` on
the ATtiny85, and `vec/tests`, `heap/tests` and `map/tests` on the RP2040
(their `gyr.toml`: 16 KB of data stacks); `test/host_corpus.sh` runs all
of them natively, plain and `--check-roots`. The same pass on the RP2350
and the ESP32-C3 (`--target`). The golden cases of §8 are in
`test/types/`, `test/ir/`, `test/resolve/` and `test/collections/`.
