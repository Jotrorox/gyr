# Standard library and drivers

The standard library is stored in `std/` and ships alongside the `gyr` binary. Because Gyr compiles whole programs, unused modules add zero bytes to an image. Every package declares its required capabilities or tier so the compiler accepts or rejects it per target core.

## Core data, formatting, and encoding

### `std.bytes`

`std.bytes` handles binary serialization for `wire`-layout structs, endian integer types (`u16be` ... `u64le`, `i16be` ... `i64le`), sequential binary parsing and building, `varint` coding, and stream framing (Tier 0).

- `to_bytes` views a `wire`-layout value as bytes with no copy on little-endian targets.
- `from_bytes` validates every enum tag, array length, and relative offset link before exposing the bytes as a typed value.
- `bytes.reader(&data)` is a zero-copy cursor: `read_u8`, `read_u16be`/`le` ... `read_u64be`/`le` and their `i` counterparts, `read_bytes(n)` (a view), `read_into`, `read_until(b)`, `read_varint`/`read_varint64`, `read_zigzag`/`read_zigzag64`, `skip`, `peek`, `remaining`, `rest`, `is_done`. Each returns `Err(bytes.Error.Short)` and moves nowhere when too few bytes are left, so `?` ends a parse at the first short field and nothing traps. `bytes.writer(&mut buf)` is its mirror (`write_*`, `write_bytes`, `write_frame`, `reserve` plus `written_mut` for a length known only at the end, `written`, `room`).
- `get_u16le(&b, at)` ... `get_i64be` and `set_u16le(&mut b, at, v)` ... `set_i64be` read and write one integer at an offset of any buffer.
- `put_varint`/`get_varint` (32 bits), `put_varint64`/`get_varint64` (64 bits, protobuf's `uint64`) and `zigzag`/`unzigzag`/`zigzag64`/`unzigzag64` (`sint32`, `sint64`) code LEB128 varints, refusing overlong and non-shortest codings.
- `frame`, `Writer.write_frame` (for data whose length is known only at run time), `Framed` and `Deframer` apply COBS framing with a CRC-8 check, so streams resynchronize on zero delimiters and drop corrupted frames. AVR uses a 256-byte flash lookup for speed. Wider targets fold the two CRC feedback bits directly and omit the table. `Framed(&mut rx, max = N)` reads frames from a UART-like source with `await framed.next()`; a `Deframer` (`bytes.deframer(max = N)`) takes bytes from anywhere, one at a time: `if d.feed(b) { use(d.received()) }`.

### `std.mem` and `std.mem.region`

On Linux, macOS and Windows, a region owns an anonymous mapping with a fixed byte budget. Use a region for a batch of allocations with the same lifetime. Use a buffer for a column that can grow and move independently. Both APIs return OS errors as `Result<…, hal.host.Errno>`. A size overflow or a request that does not fit in a region returns `ENOMEM`. An OS that overcommits virtual memory can still terminate a process when it first writes a page.

```gyr
use std.mem
use std.mem.region

fn main() {
    var scratch = region.create(1024 * 1024).unwrap()
    let keys = region.alloc<u64>(&mut scratch, 512).unwrap()
    let tags = region.alloc<u8>(&mut scratch, 512).unwrap()
    keys[0] = 9
    tags[0] = 1

    var column = mem.empty<u64>()
    if tags[0] == 1 { mem.try_push(&mut column, keys[0]).unwrap() }
    region.reset(&mut scratch)
    region.release(scratch).unwrap()
    assert(mem.values(&column)[0] == 9)
    mem.release(column).unwrap()
}
```

- `region.alloc<T>(&mut r, n)` returns a mutable slice of `n` aligned elements. Allocation leaves earlier slices valid. `region.used` includes alignment padding. `region.capacity` and `region.remaining` also report bytes. A failed allocation leaves the cursor unchanged. `reset` ends all slices and reuses the storage without clearing it.
- `mem.buffer<T>(capacity)` reserves elements up front. `mem.empty<T>()` starts with no mapping. `mem.try_reserve(&mut b, additional)` and `mem.try_push(&mut b, value)` grow geometrically, preserving the old values on allocation failure. `mem.try_extend(&mut b, src)` appends a slice in one reservation. For byte buffers, `mem.try_extend_zeroed(&mut b, additional)` appends zero bytes and lets the OS allocate fresh pages on demand. `mem.len` and `mem.capacity` count elements. `mem.pop` returns an option, and `mem.clear` retains capacity. Borrow the live prefix with `mem.values` or `mem.values_mut`. Borrow it again after any operation that can grow or shrink the buffer, even if growth failed.
- `mem.rows<T>()` owns a dynamic list of buffers. `mem.add_row(&mut rows)` appends an empty row. `mem.count(&rows)` gives the number of rows and `mem.row(&rows, i)` borrows one as a slice. Use `mem.swap_row(&mut rows, i, &mut column)` to exchange a row with an independent buffer in constant time. An empty buffer lets you take a row out, edit it and swap it back. `mem.release_rows(rows)` frees all remaining rows and the directory.
- Regions, buffers and row directories are affine. Moving or releasing an owner ends references into it. The compiler checks element layouts when it specializes the program. Use nonempty plain data such as numbers, fixed arrays, tuples and records composed of these. References, handles, booleans and tagged values cannot be read from arbitrary bytes. File-backed views use the same layout rules in `std.os.mmap`.

### `std.collections`

`std.collections` provides containers built on inline arrays and data stacks without a heap allocator.

- `Ring` (Tier 0) is a fixed-capacity circular buffer.
- `BitSet` (Tier 0) stores packed boolean flags.
- `std.collections.sparseset.SparseSet<N>` (Tier 0) stores indices in `0..N` using two words per possible index. `insert`, `contains`, `remove` and `clear` take constant time. Iterate the live indices with `entries()`. Removal moves the last member into the gap.
- `std.collections.unionfind.UnionFind<N>` (Tier 0) starts with one component per index in `0..N`. `merge(a, b)` returns true when it joins two components. Use `find(i)` for the representative, `connected(a, b)` for membership in the same component, `size(i)` for its size, `count()` for the component count and `reset()` to restore singletons. Both inline collections use `.new()` and trap on an out-of-range index.
- `std.collections.roaring` stores a set of `u32` IDs on data stacks. Start with `var ids = roaring.new()`. Use `insert`, `try_insert`, `remove`, `contains`, `len`, `is_empty`, `clear` and `next(start)` (inclusive). `try_insert` returns `Ok(false)` for a duplicate and `Err(collections.Error.OutOfMemory)` if growth fails. For each high 16-bit key, the low halves occupy a sorted array until the 4097th distinct value converts it to an 8 KiB bitmap. Conversion needs 8 KiB of temporary stack space. Dense containers keep their bitmap until empty. Insertions into earlier sparse containers can move later storage, so build in ID order when possible.
- `roaring.intersection(&a, &b, &mut out)`, `union_into` and `difference` replace a separate output bitmap. `roaring.intersection_len(&a, &b)` counts matches without allocating output. Run `gyr run --host native bench/host/filter.gyr` to compare sparse and dense filters with `BitSet` over one million rows.
- `LruCache<K, V, N>` (`std.collections.lru`, Tier 0 and up) is a fixed-capacity least-recently-used cache made with `LruCache.new()` (no heap or data stack). Keys are any `map.Key`, with expected O(1) `get`, `get_mut`, `peek`, `contains`, `put`, `push` (returning an evicted `(K, V)` pair), `remove`, `peek_lru`, `peek_mru`, `pop_lru`, `each` (MRU to LRU), `clear`, and optional `set_seed`.
- `Pool(T, N)` and `Pool(T, N, gen)` (Tier 0 and up) provide reusable slot pools with optional 1-byte generation counters.
- `vec`, `heap`, and `map` (Tier 1 and up) provide vector helpers (`insert`, `remove`, `swap_remove`, `retain`, `dedup`, `dedup_by`, `partition`, `sort`, `sort_stable`, `min_by`/`max_by`, `chunks`/`windows` returning `Slices<T>`, searches, and `vec.sum`, which adds up any integer array in its own type and traps past it), a binary heap, and an open-addressed hash map over data-stack arrays (`insert`, `entry`, `get`, `contains`, `find`, `remove`, `retain`, `reserve`, `capacity`, `clear`, `entries`, and optional `set_seed`/`seed` for collision resistance using `str.hash_seeded`). A `map` key is an integer, a `bool`, a byte string (`&[u8]`), or a struct, tuple, fixed array `[T; N]`, or fixed-mode enum (including `Option` and `Result`) of integers, `bool`s, and such composites (at most 64 scalars, an enum counting its tag plus its largest variant), such as `P { x: i32, y: i32 }`, `(i32, i32)`, or `enum Ev { Tick, Key(u8) }`. Composite keys are hashed and compared field by field, never by padding; an enum key is hashed and compared by its tag and then only its active variant's payload, so bytes left over from another variant never matter. Floats, fixed-point numbers, references, slices, and variable-mode enums (`Ev..`) cannot appear in a key.
- `set` (Tier 1 and up) is a hash set built on `map` (`[set.Slot<K>; >..]`, an alias of `[map.Slot<K, bool>; >..]`), taking the same keys, with `insert`, `remove`, `retain`, `reserve`, `set_seed`, set algebra (`union_into`, `intersection`, `difference`, `symmetric_difference`, `union_with`, `intersect_with`, `difference_with`, `is_subset`, `is_disjoint`), `clear`, and `entries`.
- `intern` (Tier 1 and up) provides `Interner` (aliased as `StringPool`), an owner struct (`var pool = intern.new()`) backed by a flat growing byte buffer and hash table returning dense `u32` IDs (`intern`, `lookup`, `contains`, `get`, `try_get`, `len`, `byte_len`, `reserve`, `set_seed`, `clear`). Slices returned by `get` remain valid across subsequent `intern` calls until `clear` or scope exit, making dynamic string-keyed maps idiomatic when paired with `[map.Slot<u32, V>; >..]`.
- `btree` (Tier 1 and up) is an ordered B-tree map over a single `[btree.Node<K, V>; >..]` growing array with caller-supplied ordering (`before: fn(K, K) -> bool`), supporting O(log n) `insert`, `get`, `get_mut`, `contains`, `remove`, `first`/`last`, `pop_first`/`pop_last`, `clear` (reusing node slots), sorted iteration (`iter`/`next`, `each`), range scans (`lower_bound`, `upper_bound`, `range`, `range_inclusive`), and O(log n + m) `&[u8]` prefix queries (`prefix`, `prefix_cursor`, `next_prefix`).
- `btreeset` (Tier 1 and up) stores ordered keys in `[btreeset.Node<K>; >..]`. Pass the same ordering function to each operation that compares keys. `insert` keeps the first equivalent key and returns whether it added a member. Use `first`, `last`, `pop_first`, `pop_last`, sorted iteration, bounds and ranges as for `btree`, with just a key per entry.
- `deque` (Tier 1 and up) is a growable double-ended queue over a `[deque.Slot<T>; >..]` ring that doubles in place, with amortized O(1) `push_back`, `push_front`, `pop_front`, and `pop_back`. It suits breadth-first search where `Ring` is too small.
- `jagged` (Tier 1 and up) stores a list of lists in CSR layout (an offsets array plus one flat items array) built by counting sort, since nested growable arrays are rejected by design.

#### Fallible growth

The `try_*` operations below check the full space requirement before writing. If the data stack or an array's `max` bound has too little room, the collection keeps its length, contents, and capacity. The ordinary operations still trap on exhaustion. Other preconditions still apply, including the index bounds on `vec.try_insert`.

| Operations | Return value |
|---|---|
| `vec.try_reserve`, `vec.try_push`, `vec.try_insert`, `vec.try_append`, `heap.try_push`, `deque.try_push_front`, `deque.try_push_back`, `jagged.try_build` | `bool`, true on success |
| `map.try_reserve`, `set.try_reserve`, `intern.try_reserve`, `map.try_set_seed`, `set.try_set_seed` | `bool`, true on success |
| `map.try_insert`, `btree.try_insert` | `Result<Option<V>, collections.Error>` with the previous value, if any |
| `map.try_entry`, `set.try_insert` or `btreeset.try_insert`, `intern.try_intern` | `Result` with the mutable value reference, a boolean for a new member, or the string ID, respectively |

The error is `collections.Error.OutOfMemory`. Replacing a value or interning an existing string works even when growth would fail. Each `try_reserve` takes an **additional** count. For a vector this checks the available space without changing the array, just like `xs.try_reserve(n)`. A statically sized data stack reserves only the proven high-water mark, so a standalone capacity query can report less room than the declared maximum. For maps and sets it grows the table as needed. For an interner it grows only the hash index. `try_intern` checks the byte buffer and span table as well.

### `std.fmt`

`std.fmt` splits formatting across tiers so logging fits inside an 8 KB microcontroller while host programs stay concise.

- Deferred logging (Tier 0) keeps format strings in a host-side `.fmt` table written beside the binary. The device sends only a 2-byte record ID and binary arguments over UART or USB-Serial-JTAG.
- Buffer and data-stack formatting (Tier 1+) formats integers, strings, fixed-point numbers, and `f32`/`f64` values (using Ryu tables in `std/fmt/ryu`) into caller-owned fixed slices (`fmt.write`) or growing data-stack byte arrays (`fmt.push`, `fmt.format_into`, and `fmt.buf`). Format placeholders support `{}`, hex (`{:x}`, `{:X}`), binary (`{:b}`), minimum width and zero padding (`{:8}`, `{:04x}`, `{:05}`), decimal precision (`{:.2}`, `{:7.3}`), alignment with an optional fill byte (`{:<10}`, `{:>10}`, `{:^10}`, `{:*^9}`), an explicit sign on numbers (`{:+}`, `{:+08.2}`), and scientific notation for floats (`{:e}`, `{:E}`, `{:.3e}`: `1.5e3`, Rust's form, shortest digits unless a precision is given). Width without an alignment right-aligns numbers and left-aligns everything else. In a whole value the specifier applies to each leaf, as hex does: `{:>3}` of `[1, 22]` is `[  1,  22]` and `{:+}` of `Some(5)` is `Some(+5)`. An argument that is a reference prints the value it refers to.
- A type's own text: `{}` of a struct or enum whose module has `display` (or `display_<type>`, in snake case, when the module holds several types: `display_date`, `display_error`) taking the value calls it and prints what it returns, a `fmt.Text<n>` (made with `fmt.text(n = 16, "...", ...)`) or a byte string (`&flash [u8]` or `&[u8]`); `{:?}` looks for `debug`/`debug_<type>` the same way. Without one, `{}` prints the value whole (below). `std.time`'s `Date`, `Time`, `DateTime`, `Timestamp`, `Weekday` and `SignedDuration`, `os.socket.SocketAddr` (`10.0.0.1:80`) and the `Error` enums of `std.bytes`, `std.stream`, `str.regex`, `std.encoding` and `lib/` print this way.
- Whole values: `{}` prints tuples `(1, 2)`, structs `P { x: 1, y: 2 }`, arrays and slices of other than `u8` `[1, 2, 3]`, `Some(3)`, `None`, `Ok(..)`, `Err(..)`, and enum variants `Dot`, `Circle(3)` or `Rect { w: 2, h: 5 }`, nested to `FMT_SHOW_DEPTH` (8) levels. The compiler writes each such argument at the call site as the literal pieces and leaf conversions that print it (a loop for an array, a match for an enum), so a program that prints no aggregate pays nothing. Integer specifiers apply to every integer inside (`{:x}` of `[255, 16]` is `[ff, 10]`). Fields private to another module are shown as `..`. `{:?}` prints the same, except that strings (`u8` arrays and slices) are quoted, with `"`, `\` and control bytes escaped. Affine values, unit quantities, and types that hold themselves through a reference cannot be printed whole, and the Tier 0 deferred logger takes only scalars.
- Host printing (native hosts and WebAssembly with WASI, `std/fmt/print.host.gyr`) exposes `fmt.print`, `fmt.println`, `fmt.eprint`, `fmt.eprintln`, `fmt.try_print`, and `fmt.try_println` directly over standard output and standard error, with empty `fmt.println()` for blank lines.
- Log decoding (`std/fmt/decode`) reads `.fmt` tables and binary log streams. On AArch64 hosts, Meson compiles `std/fmt/decode` with stage 0 `gyr` and links it directly into `gyr` for `gyr flash --monitor` and `gyr sim --log`.

### `std.reflect`

Use [compile-time reflection](concept.md#compile-time-reflection) to write
a function that handles a different set of fields for each input type.
For example, this function counts just the Boolean fields of a record.

```gyr
use std.reflect

#[reflect]
fn flags<T>(x: &T) -> usize {
    var count: usize = 0
    for f in reflect.fields(x) {
        if reflect.is<f.Type, bool>() { count += 1 }
    }
    count
}
```

- `reflect.fields(x)` visits struct or tuple fields in declaration order,
  including private fields. Use a named value or a place such as `p.inner`.
  Each iteration supplies `f.name`, zero-based `f.index`, `f.Type` and
  `f.value`. You can borrow the value or assign it if the field is mutable.
  Tuple names are `"0"`, `"1"` and so on.
- `reflect.variants<E>()` visits every variant of an enum. Each `v` has a
  name, index, payload count (`v.count`) and a flag for named fields
  (`v.named`). Construct one with `v.make { f => … }`, giving a value of
  `f.Type` for each field. To inspect an existing enum, use
  `for v in reflect.active(x)` and then `for f in reflect.fields(v)`.
- These forms expand inside `for`. A `break` or `continue` cannot target
  the expanded loop. A normal loop nested inside it works as usual.
- `match reflect.kind<T>()` selects a `reflect.Kind` arm at compile time.
  The kinds are `Bool`, `Int`, `Float`, `Struct`, `Enum`, `Tuple`, `Array`,
  `List` (bounded array), `Slice`, `Ref`, `Option` and `Other`.
  `if reflect.is<A, B>()` selects a branch by type equality. Conditions
  can combine these tests with `!`, `&&` and `||`.
- `reflect.name<T>()` gives the type's spelling. Use
  `reflect.fail<T>("reason")` to report an unsupported type at the call.
  `#[name("…")]` on a field or variant changes its reflected name for all
  consumers. Names must be unique within the enclosing record or enum.

### `std.encoding`

`std.encoding` implements JSON scanning and writing (`std/encoding/json`), TOML reading and writing (`std/encoding/toml`), decimal-to-`f64` parsing (`std/encoding/num`) using compile-time power-of-five tables, RFC 4648 hexadecimal (`std/encoding/hex`) and standard/URL-safe Base64 (`std/encoding/base64`, with strict canonical padding checks and in-place decoding), an RFC 4180 streaming CSV reader and writer (`std/encoding/csv`, supporting multi-line quoted fields, `""` escapes, custom delimiters/TSV, comments, and BOM stripping), an RFC 8949 CBOR tape parser and encoder (`std/encoding/cbor`, supporting definite and indefinite lengths, semantic tags, integer/byte/text map keys, binary16/32/64 floats, CBOR sequences via `parse_prefix`, and core deterministic validation), and URL handling (`std/encoding/url`): RFC 3986 percent-encoding and decoding (`encode` for a component, `encode_path`, `encode_form` with `+` for a space, in-place decoding), `application/x-www-form-urlencoded` query strings read as zero-copy `Pair` views (`query`/`next`, `find`, `key_is`, `value_into`) and written with `query_writer`, and URI references split into their components (`parse`: scheme, userinfo, host with IP literals, port, path, query, fragment), written back (`write`) and resolved against a base with dot segments removed (`resolve`, RFC 3986 §5.2). All run without a heap on embedded and host targets alike.

`std.encoding.der` reads one DER element at a time without copying. `der.der_read(bytes, offset)` returns a `DerTlv` with the tag and content offsets. `der.der_expect(bytes, offset, end, tag)` also checks the enclosing boundary and expected tag. Both return `None` on malformed input. The original TLS reader names remain available.

[`std.encoding.json.packed`](jsonpack.md) reads immutable JSON data embedded with `comptime io.read_bytes`. Use `gyr-json-pack` to compile a document or a directory into a binary table with shared records and indexed lookups.

`std.encoding.ini` reads a line-oriented INI dialect. `ini.reader(text)` yields `Item.Section(name)` and `Item.Pair(key, value)` through `next()`, borrowing the input. `reader.line` counts physical lines from one, including blank lines and comments. An error consumes one line. `ini.find(text, section, key)` checks the whole input and returns the last matching value. Use `""` for the section before the first header.

- Names are case-sensitive. The reader accepts LF, CRLF and an initial UTF-8 BOM, trims spaces and tabs around fields, and skips lines starting with `#` or `;` after trimming. The first `=` separates key from value. Quotes, backslashes, comment markers and further `=` signs in values are literal.
- `ini.write_section(&mut w, name)` and `ini.write_pair(&mut w, key, value)` append complete lines to a `bytes.Writer`. Invalid fields or a short buffer leave the writer unchanged.

`std.encoding.flate` (`std/encoding/flate`) compresses and decompresses DEFLATE (RFC 1951) and its zlib (RFC 1950) and gzip (RFC 1952) containers, the whole data at once, appending to a growing byte array:

- `flate.inflate(src, &mut out, max_out)` inflates a raw stream, `flate.zlib_decompress` checks a zlib header and Adler-32 (a preset dictionary is `Unsupported`), and `flate.gzip_decompress` reads every member of a gzip file, checking each one's CRC-32 and length and a header CRC when there is one. All three stop with `Limit` before appending more than `max_out` bytes, so a hostile stream cannot take more memory than the caller allows; `flate.inflate_span` also says where in `src` the stream ended. Errors are `flate.Error`: `Truncated`, `Corrupt`, `Checksum`, `Limit`, `BadHeader` and `Unsupported`.
- `flate.deflate(&mut z, src, &mut out, level)`, `flate.zlib_compress` and `flate.gzip_compress` compress at zlib's levels: 0 stores, 1-3 match greedily, 4-9 match lazily with zlib's chain lengths and lazy limits, `flate.LEVEL_DEFAULT` (6) is zlib's default. Each block's symbols are costed as a stored block, with the fixed code and with their own length-limited Huffman code (two-queue construction, lengths over the limit folded up), and sent the shortest way. On text the output is within half a percent of zlib's at every level.
- The deflater's hash chains are a `flate.Deflater<W>` the caller owns (made by `flate.Deflater.new()`, a static or a local): `W`, the window, is a power of two from 256 to 32768, and the state takes about `6 * W` bytes (192 KiB for zlib's 32 KiB window, 6 KiB for 1 KiB on a microcontroller); a zlib header names the window. The same input, level and `W` give the same bytes whatever the `Deflater` compressed before.
- `flate.adler32` and `flate.adler32_update` are RFC 1950's checksum; the CRC-32 is `std.math.crc32`'s.
- A call's instance depends on the memory space of its data: on a microcontroller, deflating both a flash constant and a RAM buffer compiles the deflater twice, so copy the constant to RAM first. `test/encoding/flate` pins the deflater's output for a text and a binary file next to zlib's streams for the same files, and `test/encoding/run.sh` checks the pinned streams with zlib itself when `python3` is available.

#### XML and YAML

`std.encoding.xml` and `std.encoding.yaml` read UTF-8 documents into a
caller-supplied array of nodes. Keep both the input and the nodes alive
while using a parsed value. Each parser accepts an optional UTF-8 BOM,
uses a fixed stack of 64 levels and returns an error with a `fault`
and a zero-based byte offset `at`. Use `xml.describe(e.fault)` or
`yaml.describe(e.fault)` for the diagnostic. A failed lookup gives a
missing value, so you can chain lookups and check `exists()` at the end.
Writers use a fixed byte buffer. Call `finish()` to close open containers
and get the number of bytes written or the first error.

##### XML

```gyr
use std.encoding.xml
use std.str

fn example() {
    var nodes: [xml.Node; 16] = [xml.NODE; 16]
    let doc = xml.parse("<feed xmlns='urn:news'><item id='7'>A &amp; B</item></feed>", &mut nodes).unwrap()
    let item = doc.child_ns("urn:news", "item")
    var buf: [u8; 32] = [0; 32]
    let title = item.text(&mut buf).unwrap()    // A & B
    var id_buf: [u8; 8] = [0; 8]
    let id = item.attr("id").text(&mut id_buf).unwrap()

    var out: [u8; 128] = [0; 128]
    var w = xml.writer(&mut out)
    w.begin("entry").attribute("id", id).chars(title)
    let n = w.finish().unwrap()
    assert(str.eq(&out[0..n], "<entry id=\"7\">A &amp; B</entry>"))
}
```

The root is the document element. Each element, attribute, text run,
CDATA section, comment and processing instruction inside the root takes
one node. `child(name)` finds the first matching direct child element.
`iter()` visits all direct content in order, including whitespace.
`attributes()` visits attributes separately. Check `kind()` and `name()`
on each value. Names include the literal namespace prefix.

`prefix()` and `local_name()` split a qualified name. `namespace_is(uri)`
compares its resolved URI and `namespace_uri(&mut buf)` returns it,
using the buffer for references or whitespace normalization. Use
`child_ns(uri, local)` and `attr_ns(uri, local)` to look up names
regardless of the chosen prefix. The default namespace applies to
elements only. Pass `""` for no namespace. The parser rejects unbound
prefixes, illegal reserved bindings and duplicate expanded attributes.

`raw()` borrows the complete markup of an element or the unexpanded
data of another node. `text(&mut buf)` decodes the five predefined
entities and numeric references, normalizes line endings and attribute
whitespace, and returns `None` if the value is missing or the buffer
is too small. On an element it concatenates all descendant text and
CDATA. XML declarations must specify version 1.0 and, if present, UTF-8
encoding.

`doc.doctype()` gives the document type node when present. Its `name()`
is the declared root and `raw()` includes the entire declaration.
Parsing processes general entities containing text or balanced markup,
parameter entities that supply declarations, and default attributes.
Allow one extra node for the document type, one per entity, element
declaration or attribute rule, and nodes for resulting markup and
attributes. The limits are 16 nested entities and a per-document
expansion budget of 1 MiB, counting replacement bytes plus one per
substitution. Recursive replacements fail.

The writer escapes `attribute` and `chars` data. It also supports
`comment`, `cdata` and `instruction`. `end()` closes the current element,
using an empty tag if it has no content. Use `bind(prefix, uri)` on
an open start tag, `write_doctype(markup, &mut nodes)` before the root
and `entity_ref(name)` in element content. The declaration is checked
before copying. `finish_checked(&mut nodes)` reparses the output to
check references and namespace bindings across the whole document.

###### XML validation

Parsing and validation are separate. Call `doc.validate_dtd(&mut scratch)`
to check the declared element content models, attributes, enumerations,
required and fixed values, ID uniqueness and IDREF targets. Validation
requires the external subset if the document declares one.

For XML Schema, parse the XSD with its own node array. The parsed
schema can be reused across documents.

```gyr
use std.encoding.xml

fn check_port() -> Result<(), xml.Error> {
    var nodes: [xml.Node; 4] = [xml.NODE; 4]
    var rules: [xml.Node; 12] = [xml.NODE; 12]
    var scratch: [u8; 32] = [0; 32]
    let xsd = "<xs:schema xmlns:xs='http://www.w3.org/2001/XMLSchema'><xs:element name='port' type='xs:unsignedShort'/></xs:schema>"
    let schema = xml.parse(xsd, &mut rules)?
    let doc = xml.parse("<port>443</port>", &mut nodes)?
    doc.validate(schema, &mut scratch)
}
```

For schemas that use `xs:include` or `xs:import`, give the entry ID and
its dependencies to `validate_catalog`. This also works for a document
without a schema location hint.

```gyr
use std.encoding.xml

fn check_catalog() -> Result<(), xml.Error> {
    let entry = "<x:schema xmlns:x='http://www.w3.org/2001/XMLSchema'><x:include schemaLocation='types.xsd'/><x:element name='port' type='Port'/></x:schema>"
    let types = "<x:schema xmlns:x='http://www.w3.org/2001/XMLSchema'><x:simpleType name='Port'><x:restriction base='x:unsignedShort'><x:assertion test='$value gt 0'/></x:restriction></x:simpleType></x:schema>"
    let catalog: [xml.Resource; 2] = [xml.resource("cfg/main.xsd", entry), xml.resource("cfg/types.xsd", types)]
    var nodes: [xml.Node; 4] = [xml.NODE; 4]
    var rules: [xml.Node; 32] = [xml.NODE; 32]
    var scratch: [u8; 64] = [0; 64]
    let doc = xml.parse("<port>443</port>", &mut nodes)?
    doc.validate_catalog("cfg/main.xsd", &catalog, &mut rules, &mut scratch)
}
```

Relative schema locations resolve against the referring resource ID.
An include must share the target namespace or omit it and adopt the
parent namespace. An import must match the declared foreign namespace.
For an import without a location, use the namespace URI as the catalog
ID. The loader follows reachable references only and reuses a document
already loaded for the same namespace. The rules array holds all their
nodes. The loader allows 16 schema documents and 2048 bytes per resolved
URI. Multi-document schemas cannot contain DTDs. Missing resources
return `Fault.External`, including when calling `validate` directly
on a schema with dependencies.

The validator checks these XSD features.

- Named and inline types, element and attribute references, groups,
  attribute groups, substitution groups, abstract declarations,
  `sequence`, `choice`, `all`, occurrence bounds, and wildcards with
  strict, lax or skip processing.
- Simple and complex content extension and restriction, mixed content,
  required, prohibited and fixed attributes, `xsi:nil`, `xsi:type` and
  conditional types with `xs:alternative`. Empty simple elements can
  use declared defaults. Validation leaves the instance tree unchanged.
- Lists, unions, whitespace rules, strings, tokens, names, QNames,
  booleans, integers, decimals, floating point, calendar and duration
  types, hex and Base64. Restrictions check enumerations, length,
  integer and decimal ranges, digit counts and patterns. Patterns use
  a full match with `std.str.regex`.
- Document-wide `ID`, `IDREF` and `IDREFS` checks. `xs:key`, `xs:unique`
  and `xs:keyref` compare decoded field text, including composite keys
  and forward references within the same element declaration.

`xs:assert`, the `xs:assertion` facet and `xs:alternative` use a bounded
XPath subset. Paths support `.`, child steps, `.//`, attributes, wildcards,
prefixes and unions. Tests can use `$value`, decimal or string literals,
comparisons, parentheses, `and`, `or`, `not`, `count`, `exists`, `empty`,
`string-length`, `matches` and integer `mod` with a positive literal
divisor. For example, `@start le @end and count(item) gt 0` checks two
attributes and requires at least one child. Scalar comparisons require
at most one selected node per operand.

This is a subset of XSD. It does not implement full XPath, the complete
XSD regular expression dialect, `redefine`, `override`, open content or
all schema consistency checks. Distinct local declarations with the same
expanded name in one content model can return `Fault.Unsupported`.
Use a reference to a single global declaration for repeated elements.

Size scratch for a decoded value plus its largest facet, an expression
and its operands, or both values of a key comparison. Collections need
space for a working copy of the current member. `Fault.Short` reports
insufficient scratch. `Fault.Full` covers node capacity, the schema
document limit and the 128 nodes tracked for IDs and references.
Sequence and choice models allow 64 element positions after expanding
bounded repetitions. Unbounded tails loop. A larger model returns
`Fault.Model`. `Fault.Schema` reports schema errors and
`Fault.Unsupported` flags unsupported constructs. Instance errors
include `Fault.Content`, `Fault.Required`, `Fault.Fixed`, `Fault.Invalid`
and `Fault.Identity`.

###### External XML resources

`xml.parse` does no I/O. It accepts `SYSTEM` and `PUBLIC` identifiers
and returns `Fault.External` on references to unavailable entities.
Applications choose which resources to supply. Treat document
identifiers as untrusted input and map allowed identifiers to known
paths or URLs before fetching anything.

```gyr
use std.encoding.xml

fn check_order() -> Result<(), xml.Error> {
    let source = "<!DOCTYPE order SYSTEM 'order.dtd'><order/>"
    let catalog: [xml.Resource; 1] = [xml.resource("order.dtd", "<!ELEMENT order EMPTY>")]
    var nodes: [xml.Node; 8] = [xml.NODE; 8]
    var storage: [u8; 128] = [0; 128]
    var scratch: [u8; 32] = [0; 32]
    let doc = xml.parse_with_resources(source, &mut nodes, &catalog, &mut storage)?
    doc.validate_dtd(&mut scratch)
}
```

`parse_with_resources` loads external subsets and parsed general and
parameter entities by system identifier. Use unique, nonempty IDs.
A relative reference inside a resource with an absolute URI resolves
against that URI, with a 2048-byte resolution buffer. Other IDs match
literally. Storage must hold the document followed by all catalog data
in order. The result borrows storage and nodes. Error offsets into
external data use this same layout. Missing resources fail without
falling back to the filesystem or network.

For an XSD selected by `xsi:schemaLocation` or
`xsi:noNamespaceSchemaLocation`, `doc.schema_location(&mut scratch)`
extracts the hint for the root namespace.
`doc.validate_location(&catalog, &mut rules, &mut scratch)` looks up
that exact ID and calls the same catalog loader for its dependencies.

The following functions return an `xml.Resource` backed by the supplied
data buffer. A resource that does not fit returns `fetch.Error.Full`.

- On hosts, `std.encoding.xml.fetch.read_file(id, path, &mut data)`
  keeps the catalog ID separate from the file path.
- `await fetch.get(&mut conn, uri, &mut head, &mut data)` sends one
  GET over a dedicated stream. The caller handles connection setup,
  TLS verification, timeouts and closing.
- `await client.download(uri, anchors, &mut head, &mut data)` from
  `std.encoding.xml.fetch.client` opens an HTTP or HTTPS connection.
  Enable `features = { net = ["tls"] }` under `[std]`. HTTPS requires
  trust anchors, for example from `tls.system_roots`. Use a DNS name
  for HTTPS. The TLS client checks the certificate's DNS names and
  cannot verify an IP address using an IP-only certificate entry.
  The default `timeout_ms` is 10000. Both HTTP readers require status
  200 and never follow redirects.

##### YAML

```gyr
use std.encoding.yaml
use std.str

fn example() {
    var nodes: [yaml.Node; 16] = [yaml.NODE; 16]
    let input = "---\ndefaults: &base {port: 8080}\nweb: *base\n--- !!str 123"
    var docs = yaml.parse_all(input, &mut nodes).unwrap()
    let port = docs.next().unwrap().path("web.port").as_i64().unwrap()
    assert(str.eq(docs.next().unwrap().as_str().unwrap(), "123"))

    var out: [u8; 128] = [0; 128]
    var w = yaml.writer(&mut out)
    w.begin_mapping().key("ports").begin_sequence().int(port).end()
    let n = w.finish().unwrap()
    assert(str.eq(&out[0..n], "\"ports\":\n  - 8080"))
}
```

`yaml.parse` expects one document. `yaml.parse_all` parses the entire
stream into the supplied nodes and returns an iterator over its roots.
An empty stream has zero roots. The reader supports `---` and `...`
markers, comments, block and flow mappings and sequences, multiline
plain and quoted scalars, and literal `|` and folded `>` block scalars
with indentation and chomping indicators.

Anchors and tag handles are local to one document. Each alias takes
one node and refers to the most recent preceding anchor of that name.
`is_alias()`, `alias()`, `anchor()` and `target()` expose the link.
Lookups and conversions follow it automatically. Recursive graphs are
possible, so bound traversal when walking every descendant. To follow
the optional `<<` merge convention, use `get_merged(key)`. Explicit
members take priority, followed by sources in sequence order. This
lookup returns a result and limits traversal to 64 levels and 4096
mapping visits. Ordinary `get` treats `<<` as a literal key.

The reader accepts `%YAML 1.2`, `%TAG`, local tags, verbatim URIs and
shorthand tags. `tag()` returns the spelling and `tag_uri(&mut buf)`
expands its handle and decodes percent escapes. Core tags such as
`!!str`, `!!int`, `!!bool`, `!!float`, `!!null`, `!!map` and `!!seq`
control typing. Custom tags stay available as metadata. They never
invoke application code.

Allow one node per collection or scalar value. Use `get(key)` for a
literal key, `at(index)` for a sequence, or `path` for dotted paths.
`iter()` visits members in source order. `key()` borrows the original
key without quotes and `key_text(&mut buf)` decodes escapes. Simple keys
are strings. Explicit keys introduced by `?` can also be sequences or
mappings. They take their own nodes. Use `key_node()` on the associated
value to inspect the key. Duplicate simple keys are rejected.
Use `is_null()`, `as_bool()`, `as_i64()`, `as_u64()`, `as_f64_bits()`
or, on hosts, `as_f64()`. Integers can be decimal, hexadecimal or
octal. Quoted values, dates and words such as `yes` stay strings.
`as_str()` borrows a string that needs no decoding. `text(&mut buf)`
also handles escapes and multiline blocks.

The writer emits indented block collections, quotes keys and strings,
and writes empty collections as `{}` or `[]`. Supply each key once.
`document()` closes open collections and starts a marked document.
Call `anchor("name")` or `tag("!!str")` before a value and
`alias("name")` in place of a value. The caller supplies aliases
in declaration order. Write complex keys between `begin_key()` and
`end_key()`, then write their values.
On a short output buffer the writer error's `needed` field gives the
complete encoded length.

#### Typed JSON

`std.encoding.json` maps JSON to ordinary Gyr types using
[`std.reflect`](#stdreflect). The caller supplies the parser's node array
and the writer's output buffer. This example reads a record, checks it
and writes compact JSON.

```gyr
use std.encoding.json

struct Server {
    #[name("host")] address: [u8; ..64],
    port: u16,
    tls: Option<bool>,
}

fn main() {
    var nodes: [json.Node; 8] = [json.NODE; 8]
    let text: &[u8] = "{\"host\":\"localhost\",\"port\":8080}"
    let s = json.from_text<Server>(text, &mut nodes).unwrap()
    assert(s.port == 8080 && s.tls.is_none())
    var out: [u8; 128] = [0; 128]
    let n = json.to_text(&s, &mut out).unwrap()
    assert(n > 0)
}
```

For a parsed document or subtree, call `json.decode<Server>(v)`.
`json.update(v, &mut s)` changes an existing value in place. Omitted
struct fields keep their values, including in nested structs. Arrays,
options and enum payloads are replaced as a whole. An error can leave
earlier writes in place. To embed the result in a larger document or use
indentation, call `json.encode(&mut writer, &s)` and finish the writer.
When the buffer is too small, `to_text` returns `Err` with the required
byte count in `needed`.

| Gyr type | JSON mapping |
|---|---|
| Struct | Object keyed by reflected field names. Unknown members are ignored. The first occurrence of a repeated key wins. |
| `Option<T>` | `null` or the representation of `T`. Missing optional fields decode as `None`, which encodes as `null`. |
| `bool`, integers, floats | Booleans or numbers. Integers must fit and have no fraction or exponent. Float decoding uses `as_f64` on hosts. Non-finite floats encode as `null`. |
| `[u8; ..N]` | String copied and unescaped into at most `N` bytes. |
| `&[u8]` | String borrowed from the input. Escapes require a copying destination. |
| Tuple, `[T; N]` | Array of exactly the declared length, including for fixed byte arrays. |
| Other `[T; ..N]` | Array of at most `N` elements. Other slices support encoding only. |
| Enum | A unit variant is a string such as `"Off"`. Payload variants are single-key objects such as `{"Fixed":7}`, `{"Pair":[1,true]}` or `{"Range":{"lo":1,"hi":5}}`. |
| `json.Value` | A view of the subtree that borrows both input and nodes. Encoding preserves its raw JSON. |

Keep borrowed storage alive while using the decoded value. Decoding returns
`json.Error` with a `fault`, byte offset `at` and innermost `field` name
(empty when unavailable). A missing required field points to its enclosing
object. Use `json.describe(e.fault)` and `json.line_col(text, e.at)` for a
message and position. Unsupported Gyr types produce a compile-time error.

### `std.time`

`std.time` provides target-independent calendar and duration utilities with no OS dependency (Tier 0 and up):

- Proleptic Gregorian civil dates (`Date`, `Time`, `DateTime`, `Weekday`, `days_from_civil`, `civil_from_days`, `weekday`, `day_of_year`, leap-year and validation helpers) and bidirectional conversion with signed 64-bit Unix timestamps (`Timestamp`, `from_unix`, `from_timestamp`, `from_timestamp_offset`, `to_unix`, `to_timestamp`, `to_utc`).
- `add_days(date, n)`, `add_months(date, n)` and `add_years(date, n)` take signed `i64` counts and return `Option<Date>`. Invalid input dates and results beyond the `i32` year range give `None`. Month and year shifts clamp to the destination month's last day when needed. January 31 plus two months is March 31.
- RFC 3339 formatting (`format_rfc3339`, `format_rfc3339_secs`, `format_rfc3339_millis`, `format_rfc3339_nanos`, `format_unix_rfc3339`) and parsing (`parse_rfc3339`, `parse_date`, `parse_time`).
- HTTP `Date` headers per RFC 9110 §5.6.7 (`format_http_date`, `format_unix_http_date` for IMF-fixdate, and `parse_http_date` accepting IMF-fixdate, RFC 850, and ANSI C `asctime()` formats).
- `Duration` and `SignedDuration` helpers (checked/saturating arithmetic, scaling, timestamp `diff`, human-readable `format_duration` and compound `parse_duration`).
- Time zones (`time.tz`): `parse_rule` reads a POSIX `TZ` rule (`"CET-1CEST,M3.5.0,M10.5.0/3"`, `"<+0530>-5:30"`, Julian `Jn` and `n` days) into a `Rule`, and `rule_offset(&r, unix)` gives its offset from UTC at a moment; `tzif_offset(data, unix)` reads a TZif file's bytes (versions 1 to 4, as `/usr/share/zoneinfo` holds them; its footer rule past the last transition). Both are pure and allocate nothing; `os.clock` uses them for the host's local time.

`tz.rule_next(&rule, unix)` and `tz.tzif_next(data, unix)` find the first scheduled transition strictly after the given Unix second, including future changes from a TZif footer rule. A `Transition` gives `unix` and the offsets `before` and `after` in seconds east of UTC. They can coincide for an abbreviation change. `None` means there is no later transition or the data could not be read.

On hosts with a zoneinfo database in `/usr/share/zoneinfo` or `/var/db/timezone/zoneinfo`, `os.clock.load_zone("Europe/Berlin", &mut buf)` reads a named zone independently of the local clock. Pass `&buf[0..n]` to the TZif functions using the returned byte count. A short buffer gives `ERANGE`. Missing zones return an OS error. There is no bundled database or Windows zone-name translation.

### `std.str`, `std.math`, `std.crc16`, `std.crypto`, `std.simd`, `std.cpu`, `std.build`

- `std.str` offers UTF-8 validation and iteration over `[u8]` slices, splitting (`split`, `split_str`, `lines`, `fields`, `split_once`; `sp.rest()` is what a split has not taken yet, so `let verb = f.next(); let args = f.rest()` stops after a piece), joining (`push_join` onto a growing array, `join_into` a fixed buffer), searching, trimming, glob matching (`str.glob("*.gyr", name)`: `*`, `?`, `[a-z]`, `[!..]`, `\` escapes, linear time), and number parsing (`parse_u32`, `parse_i32`, `parse_u64`, `parse_i64`, `parse_hex`; `parse_u64_radix`/`parse_i64_radix` for bases 2 to 36, `parse_int` reading a sign and a `0x`/`0o`/`0b` prefix; `parse_f64`, `parse_f32` and `parse_f64_bits`, correctly rounded by `std.encoding.num` on every part, accepting `inf`, `infinity` and `nan`).
- `std.str.casefold` applies Unicode 17.0 default full case folding. `casefold.eq("Straße", "STRASSE")` is true. `casefold.chars(text)` iterates the folded scalars without allocating, replacing each invalid byte with U+FFFD like `utf8.chars`. `casefold.mapping(cp)` returns one scalar and up to two more, with unused trailing positions set to zero. This comparison is locale independent and applies no normalization.
- On hosts, `str.find`, `find_from`, `eq` and `count` scan 64-byte SIMD blocks with bounded tails. On x86-64, mask counts use SSE2 or AVX2 byte sums. Devices retain byte loops for these string operations.
- `std.math.crc32c` computes the Castagnoli checksum with a software fallback and CPU dispatch on hosts. The separate [write-ahead log package](wal.md) uses it for record headers and payloads.
- `str.regex` compiles a regular expression into a `Regex<n>` of at most n instructions (`regex.new(p)` gives a `Regex<64>`, `regex.compile(n = 256, p)` sizes it) and runs it as a Pike VM: no backtracking, no heap, time linear in the text for every pattern, leftmost-first matches as Perl and RE2 choose them. The syntax is `.`, `[...]` and `[^...]` classes with ranges, `\d \w \s \D \W \S`, `\b \B ^ $`, `* + ? {m} {m,} {m,n}` and their lazy forms, `|`, groups `(...)` and `(?:...)`, and escapes up to `\xHH`. `is_match`, `full_match`, `find`/`find_at` (a `Span`), `captures` (up to the groups a fixed array holds), `matches` (every match, an iterator), `count` and `replace` (with `$0`-`$9`) work on byte slices; `regex.Error` says why a pattern is refused (`Syntax`, `Unclosed`, `Repeat`, `TooBig`, `TooDeep`). `str.ints(s)` walks the whole numbers in a text with `str.next_int(&mut it) -> Option<i64>`, skipping the bytes between them: those of `"p=0,4 v=3,-3"` are 0, 4, 3, and -3, and a `-` counts as a sign only when no digit comes before it, so the range `"1-3"` holds 1 and 3. Like a `Split`, the walk is a view and a position and needs no data stack. Gyr has no heap-allocated `String` type.
- `std.math` and `std.crc16` provide pure f32 transcendentals (`sin`, `cos`, `sincos`, `tan`, `atan`, `atan2`, `asin`, `acos`, `exp`, `exp2`, `log`, `log2`, `log10`, `pow`, `hypot`), their f64 counterparts with an `_f64` suffix (`sin_f64` ... `hypot_f64`, plus `frexp_f64`, `ldexp_f64` and constants such as `PI_F64`; `math.scalar64`: fdlibm's algorithms in arithmetic alone, so every FPU gives the same bits, each result within 1 ulp, C's special values for signed zeros, infinities and NaN, exact trigonometric reduction of any argument, and exact `log2`, `exp2` and `log10` at powers of two and ten), scalar helpers (`clamp`, `saturate`, `lerp`, `inv_lerp`, `remap`, `smoothstep`, `sign`, `fract`, `wrap`, `deg_to_rad`, `rad_to_deg`, `approx_eq`), `Vec2`/`Vec3`/`Vec4`, column-major `Mat4` (with Metal/Vulkan `[0, 1]` `perspective`, `ortho`, `look_at`, `invert`), `Quat` (with `slerp` and `to_mat4`), 2D/3D geometry and collision helpers in `math.geom` (`Rect`, `Circle`, `Aabb`, `Ray`, `point_in_rect`, `point_in_circle`, `recs_overlap`, `rec_intersection`, `circles_overlap`, `circle_rect_overlap`, `point_in_triangle`, `segments_intersect`, `point_in_aabb`, `aabbs_overlap`, `spheres_overlap`, `ray_box`, `ray_sphere`, `ray_plane`), deterministic `Rng` (`xoshiro256**`), CRC-16, and CRC-32 (accelerated on RP2040 and RP2350).
- [Encrypted storage](storage.md) covers `std.crypto.storage` authenticated records, atomic files in `std.os.storage`, native credentials in `std.os.keychain` and keychain-backed files in `std.os.vault`.
- `std.crypto.sha1` provides `digest_of` and incremental `new`, `update` and `finish` for protocols that require SHA-1, including the WebSocket handshake and WPA.
- `std.crypto.rsa.verify_sha256(key, message, signature, pss)` verifies with SHA-256 using PSS or PKCS#1 v1.5. The key is a DER RSAPublicKey or SubjectPublicKeyInfo of 2048–4096 bits. `verify_sha256_digest` takes a finished digest and, like `tls.rsa_verify`, only a bare RSAPublicKey as found by X.509 parsing. `verify_pkcs1_digest(key, digest, signature)` checks PKCS#1 v1.5 over a finished SHA-256, SHA-384 or SHA-512 digest. `rsa.verify_sha1(key, message, signature)` accepts both key forms from 1024 bits up for legacy signatures.
- On hosts, `rsa.generate_2048()` returns an `Rsa2048` private key and `rsa.generate_1024()` an `Rsa1024` for protocols that demand it. Both use OS randomness and return `None` on failure. Generation takes variable time. On an Apple M5 core 2048 bits took 260 ms on average and up to about a second over 100 keys, and one decryption takes 3 ms. Generate keys once at startup. `rsa.public_der(&key, &mut out)` writes a DER SubjectPublicKeyInfo of 162 or 294 bytes and returns its length, or `None` if `out` is too short.
- `rsa.decrypt_v15(&key, ciphertext, &mut out)` expects a ciphertext as long as the modulus and a known plaintext length set by the output slice, at most 117 bytes for 1024 bits and 245 for 2048. It returns false for a public length error or RNG failure. Invalid padding or a ciphertext at or above the modulus produces deterministic substitute bytes and returns true. The calling protocol must authenticate the result. The private operation uses the Chinese remainder theorem with blinded exponents and no secret-dependent branch or address. See the [OpenSSL interoperability test](../test/tls/rsa/rsa_openssl.gyr).
- `std.crypto` defines `Sha256`, `Aes128`, and `Rng` traits with software implementations and automatic dispatch to hardware engines in `std/hal/accel/`.
- `std.crypto.aes128` provides in-place ECB, CTR and streaming CFB8. Expand the 16-byte key once with `let s = aes128.new(&key)`. Pass a separate 16-byte feedback register for each direction to `aes128.cfb8_encrypt(&s, &mut send_iv, &mut data)` and `aes128.cfb8_decrypt(&s, &mut recv_iv, &mut data)`. Each call updates the register, so packet boundaries can fall anywhere. CFB8 provides no authentication. Software AES-256 block operations use `aes128.new256(&key)` with a 32-byte key, `encrypt_block256` and `decrypt_block256`.
- Hosts select AES-NI (`aesni` on x86-64) or Arm AES (`aes` on AArch64) at runtime. Host key expansion and the software fallback use arithmetic in place of secret-indexed tables. Device software still uses S-box tables. Run `gyr run --host native bench/host/cfb8.gyr` to measure a single stream.
- `std.simd` defines `Simd(T, N)`, masks, shuffles, and reductions. `std.cpu` exposes `cpu.require(F)` and `cpu.has(F)` for `#[dispatch]` selection.
- `std.build` says what the build is: `build.DEBUG` is `true` in a debug build (`[target] opt = "debug"` in `gyr.toml`, or `gyr build`, `run` or `test` with `--debug`) and `false` otherwise. The compiler sets the constant, so a branch on it is folded away and a library's checks for its caller's mistakes cost nothing in other builds. `lib/gui` uses it to report an unbalanced `open`/`end` and the caps a frame ran into, to warn of a widget asked what pass 2 answers before pass 2 ran, and to turn its inspector on with F12.

## Concurrency and executors

### `std.exec`

`std.exec` contains both cooperative async executors and timer handling.

- `std/exec/micro` fits Tier 0 parts with up to 8 static stackless tasks, timer and flag waits, and round-robin polling.
- `std/exec/full` runs on Tier 1, Tier 2, and Tier 3 targets with wakers, a sorted deadline queue, `select`, `join`, `with_timeout`, `Watch`, task pools, and up to 3 priority levels via software interrupts.
- Select an executor with `--exec micro` or `--exec full`, or `[std] exec` in `gyr.toml`. For multi-core parts, `--exec N=micro|full` or `[core.N] exec` sets the executor for core `N`.

### `std.sync` and `std.thread`

- `std.sync` provides `Atomic<T>`, `Critical<T>`, `Queue`, `Spsc`, `Signal`, `Channel`, `Mutex`, and `Watch`. `Atomic` and `Critical` guard data shared between an interrupt handler and main code on one core. `Spsc`, `Channel`, and `Watch` may be marked `shared` to pass flat values across cores or host threads.
- `std.thread` (Tier 3) manages isolated `#[thread]` worker pools, typed cross-thread queues, `thread.spawn_contained` for fault-isolated workers, and `thread.blocking` for offloading blocking C calls.
- `thread.qput(buffer)` moves a `mem.Buffer<T>` into its bounded type-specific host queue. Receive it with `thread.qget<mem.Buffer<T>>()`. A `mem.region.Region` moves the same way. Borrow the allocated prefix again with `region.bytes(&r)`, which includes alignment padding. The sender loses the owner and all views into it. Only the descriptor crosses the queue. The receiver must release the mapping or pass it on.
- `qput` waits for room and `qget` waits for an item. Every worker using the same concrete type shares one queue. Arrange separate message types or a handshake for replies, and drain queued owners at shutdown. A worker trap does not unwind or return a received owner. `qpoll` overwrites an existing value and accepts flat copies only. Other affine resources, references and data-stack storage cannot cross these queues.
- `thread.qoffer(value)` tries to enqueue a flat copy and returns false when full. [Bounded worker pools and TCP handoff](host-io.md#bounded-service-workers) use this for backpressure.
- `thread.take_or_init(initial)` gives the first caller its initial value. Later callers wait for a value from the same type's queue. Reserve a distinct flat type for each resource, return its value with `thread.qput(value)` on every path and avoid recursive acquisition. A worker that traps while holding the value can leave other workers waiting.
- `thread.mutex()` reserves a blocking mutex from a bounded pool and returns `None` if all slots are in use. Pass copies of its handle to workers. Pair each `thread.acquire(&m)` with `thread.relinquish(&m)`. The owner calls `thread.release_mutex(m)` once after all users have finished. Copies become invalid on release.
- `thread.handoff(start, job)` calls a zero-argument function that spawns a worker and returns its handle or a spawn error. On success it sends the first message and waits for acknowledgement. The worker must begin with `thread.receive_start<Job>()`. Reserve that message type for this handshake.
- [Worker placement and durable file writes](host-io.md) covers `thread.affinity`, `pin` and `set_affinity`, portable file sync operations and registered Linux io_uring batches.

## Networking, HTTP, TLS, and Wi-Fi

See [Networking and HTTPS](networking.md) for a runnable client, migration notes and platform limits.

- `std.net` provides hostname resolution, TCP and UDP. Tier 2 uses the Gyr IPv4 stack with ARP, ICMP, DHCP and asynchronous A and AAAA queries. Tier 3 uses OS sockets with IPv4, IPv6 and the system resolver. [Device feature selection](networking.md#keeping-device-images-small) drops unused transports, rings and counters at compile time.
- `std.http` provides HTTP/1.1 request and response views, streaming bodies, custom headers, chunked transfers and keep-alive. A request's `path` and `query` are as sent. Use `std.encoding.url` to decode them.
- [`std.ws`](networking.md#websockets) upgrades HTTP/1.1 connections on either end of a WebSocket. Stream text and binary messages over TCP or TLS with caller-owned buffers, concurrent reads and writes, and optional heartbeats. See [compression](ws-compression.md), [reconnecting clients](ws-reconnect.md), the [echo example](../examples/ws_echo/src/main.gyr) and the [SuperMini browser test](../examples/ws_supermini/README.md).
- [`lib/irc`](../lib/irc/README.md) provides IRCv3 clients with asynchronous DNS, SASL, request and delivery tracking, server history and channel rosters. Its [bot framework](../lib/irc/BOTS.md) includes account permissions, scheduling and a mock server. See the [bot](../examples/irc_bot/src/main.gyr) and [desktop chat](../examples/irc_chat/README.md).
- `std.tls` adds [TLS 1.3 and opt-in TLS 1.2](networking.md#verifying-a-tls-server) behind `[std] features = { net = ["tls"] }`, with X25519, optional P-256 client key exchange, ChaCha20-Poly1305, AES-128-GCM, ALPN, RSA-PSS signing, mutual TLS and P-256 certificate issuance. Hosts can load system roots or a PEM bundle.
- `std.wpa` implements WPA2-PSK key exchange for ESP32-C3 Wi-Fi connections.
- `std.stream` defines the async `Stream` trait (`read`, `write`, `close`) used across pipes, sockets and TLS, and its halves `Source` and `Sink`. `stream.read_exact(&mut s, &mut buf)` fills a buffer (`Err(Closed)` if the peer stops first) and `stream.copy(&mut a, &mut b, &mut chunk)` pumps one stream into another. `Reader<T, n>` (`stream.reader(&mut conn)`) reads through an n-byte buffer: `read_line` (cutting `\n` or `\r\n`), `read_until`, `read_byte`, `read`, `fill`, `buffered` and `consume`, each line a view into the buffer, `Err(TooLong)` when one does not fit. `Writer<T, n>` (`stream.writer(&mut conn)`) gathers small writes until the buffer fills or `flush`. A `Reader` is a `Source` and a `Writer` a `Sink`, so the helpers take either.

For a bounded transfer, `await stream.copy_limit(&mut src, &mut dst, &mut chunk, limit)` stops at EOF or the byte limit and returns the count. It never requests bytes past the limit. A zero limit performs no I/O. Both copy functions require nonempty scratch space when there is data to request, otherwise they return `stream.Error.NoSpace`. A failed write can leave the source ahead of the destination.

- `bytes.reader(data)` implements `Source` and `bytes.writer(&mut buf)` implements `Sink`. Each write either fits entirely or returns `NoSpace` without changing the byte writer.
- On hosts, `use os.file.stream as fstream` and `var cursor = fstream.at(&f, offset)` give an async source and sink borrowing a regular file opened without append mode. The cursor tracks its own position. On `Reset`, inspect `cursor.error()` for the OS error. The owner still closes the file.
- For synchronous positioned reads, `file.read_exact_at(&f, &mut buf, offset)` fills the buffer without moving the file position. Early EOF returns `EIO` and leaves the prefix already read in the buffer.

## Operating system, shaders, and programmable I/O

### `std.os`

On [Android](android.md#write-native-code), `os.file.read_asset` reads
packaged assets and `os.path.home_dir` names the app's private directory.
`os.stdio` writes to the Gyr tag in logcat. Both Android targets use `epoll`
and omit subprocesses and Gyr worker threads.
Use [`os.android`](android.md#activity-services) for Back handling, activity
state, permissions, document picking, sharing, haptics, PCM audio output
and accelerometer or gyroscope readings. Keep platform-specific imports
in `.android.gyr` files in a shared mobile project.

On [iOS](ios.md), `os.file`, `os.path`, sockets and `kqueue` use Darwin
services in the app sandbox. Read bundled files with `os.file.read_asset` or resolve them with `os.path.asset` and
use the sandbox home or temporary directory for writes. The iPhone targets
are tier 2 and omit subprocesses and Gyr worker threads.

On [WebAssembly](wasm.md), WASI Preview 1 supplies streams, files and directories under preopened paths, clocks, arguments, environment variables, random bytes and async waits. Private file maps use a snapshot in linear memory. Availability of these services depends on the imports and permissions the runner supplies.

On desktop hosts, `std.os` (Tier 3) wraps host manifests into typed modules for files (`os.file`, including one-shot `read_to`, `write_all`, `append_all`, `copy`, `rename`, `exists`, `is_file`, `is_dir`, `size`, `mtime`, a path's `stamp` (when it was last written and its size, to see whether it changed), scoped `with_open`/`with_create`, and formatted `file.print`/`file.println`), file positions and metadata (`seek` with `file.Seek.Start`/`End`/`Current`, `position`, `truncate`, `stat`/`lstat`/`fstat` giving a `Metadata` of kind, size, mtime and mode, `chmod`, `readonly`), symbolic links (`symlink`, `readlink`, `is_link`), advisory whole-file locks (`lock`, `lock_shared`, `try_lock`, `try_lock_shared`, `unlock`: `flock` on POSIX, `LockFileEx` on Windows) and `write_atomic` (a sibling temporary file written, synced and renamed over the path, so a reader sees the old bytes or the new ones) and `write_atomic_mode` (sets explicit read, write and execute permissions before the rename), paths (`os.path`: `basename`, `dirname`, `ext`, `stem`, `is_abs`, `join`; `clean` resolving `.`, `..` and repeated separators as text, `with_ext`, `relative_to`; and from the OS `canonicalize` (realpath), `home_dir`, `temp_dir`, `exe_path`), directories (`os.dir`, including `create_all` (`mkdir -p`), `remove_all` (links removed, never followed) and a `Walker` over a tree, depth first, `walk` or `walk_contents_first`, with `walk_path`, `walk_name`, `walk_skip`, to 32 levels and holding no heap), secure temporary files and directories (`os.temp`: `create_file`, `create_dir`, their `_in` forms, made with `O_EXCL` and 0600/0700 under random names, and `with_dir`, which removes the directory after its body), file and directory change notifications (`os.watch`: a `Watcher` of up to 32 paths, `next` without waiting and `await wait` parking the task in the wake source, so it can be `select`ed against window events; kqueue `EVFILT_VNODE` on macOS, inotify on Linux, `ReadDirectoryChangesW` on a completion port of its own on Windows; a file replaced by an editor's rename-over save is watched again and reported as `Modified`), memory maps (`os.mmap`), child processes (`os.process`, including [supervised children](host-io.md#supervised-children), `args`, `run`, and `output`; a program name without a separator looked up on `PATH` (`find`), the child's `current_dir`, `env`, `env_remove` and `env_clear`, `try_wait`, `await wait_async` (a pidfd in the wake source on Linux, else polling), `kill`, and `capture`, which reads stdout and stderr at once so a child that fills one pipe cannot stall), TCP and UDP sockets (`os.socket`, with `tcp.peer_addr` and `tcp.set_nodelay`), environment and arguments (`os.env`, including `arg_to`, `get_to`, `has`, `each_arg`, `cwd`, `chdir`; `set` and `unset`, which children inherit, and the variables listed with `vars`/`next_var` or `each_var`), clocks (`os.clock`: the monotonic clock and `Instant`, and the wall clock as `std.time` values, `timestamp()`, `wall()` in UTC, `local()`, `to_local(ts)`, `local_offset()` and `local_offset_at(ts)` in the host's zone: `TZ` (a POSIX rule or a zone name) or `/etc/localtime` through `time.tz` on macOS and Linux, the system's zone on Windows), standard I/O (`os.stdio`, including `read_line`, `read_all`, and `is_tty`), signals (`os.signal`), and top-level `os.strerror` and `os.exit`. Its wake layer supports `io_uring` and `epoll` on Linux, `kqueue` on macOS (AppKit's run loop, `os.runloop`, for a program that uses `std.win`), and IOCP on Windows.

For a zero-copy snapshot, open the file, call `mmap.map(&f)`, then close the file. The mapping owns the pages. Both of these operations return `Result<&mapped [T], mmap.ViewError>` and the slice ends when you move the mapping into `mmap.unmap(m)`.

- `mmap.values<Row>(&m)` reads the whole file as rows. An empty file gives an empty slice. A trailing incomplete row gives `PartialElement`.
- `mmap.view<Row>(&m, byte_offset, row_count)` reads a table within the file. A range outside the mapping gives `OutOfBounds`, and an address that fails the alignment requirement of `Row` gives `Misaligned`.

Use plain data such as a struct of fixed-width integers and fixed arrays. The compiler rejects types containing references or invalid bit patterns such as `bool`. The file must match the target's layout, including padding and byte order. Validate the snapshot version and application-specific fields separately. Keep the underlying file unchanged while mapped. Truncating it can fault a reader. To publish a new snapshot, replace the file atomically.

### `std.cli`

`std.cli` parses command-line arguments with no heap, in the style of `lexopt`: `cli.from_env()` (the program's own arguments; on a target without them, none) or `cli.parse(&list)` gives a `Parser`, and `cli.next(&mut p)` gives each argument as a `cli.Arg`: `Short(b)` for `-v` (and each letter of `-abc`), `Long` for `--name` (`cli.name(&p)`, `cli.is(&p, "out")`), or `Value` for a positional argument or anything after `--` (`cli.text(&p)`). `cli.value(&mut p)` takes an option's value (`-ofile`, `-o file`, `--out=file`, `--out file`) and `optional_value` only an attached one; `remaining` gives what is left, for a subcommand's own parser; `parse_u32` and `parse_i64` read a value as a number. Errors are a `cli.Error` (`MissingValue`, `UnexpectedValue`, `TooLong`, `Unknown`, `BadValue`) that `cli.describe` turns into text. An argument is held in a 4096-byte buffer inside the parser (`ARG_MAX`).

### `std.gpu`, `std.shader`, and `std.program`

See [GPU diagnostics and live editing](graphics.md#gpu-diagnostics), [named render passes](graphics.md#named-render-passes) and [ordered uploads and retirement](graphics.md#streaming-texture-regions-and-retiring-resources).

- `std.program` parses `program` blocks at compile time into a timed sequence AST for `std/hal/engines/pio` or `std/hal/engines/cpu`.
- `std.shader` parses `shader` blocks at compile time into a typed Lane Gyr AST and checks binding and varying types. Compute stages support 1D, 2D, and 3D workgroups (`workgroup N`, `workgroup (X, Y)`, `workgroup (X, Y, Z)` with `id: u32`, `simd<u32, 2>`, or `simd<u32, 3>`, dispatched with `groups = N`, `(X, Y)`, or `(X, Y, Z)`).
- `std.gpu` drives GPU devices, command queues, affine buffers, textures, render passes, and timestamp queries through `std/gpu/metal` (default on macOS and iOS), `std/gpu/vulkan` (Linux, Windows and MoltenVK), or `std/gpu/cpu` (CPU lanes). `gpu.clear_color(g, r, g, b, a)` sets the colour a pass that clears is cleared to, for the window's image and a target texture alike (black until set). `gpu.srgb(g)` makes the window's images sRGB (Metal's `BGRA8Unorm_sRGB`, Vulkan's `B8G8R8A8_SRGB`), so that blending happens in linear light: shaders write linear colour, the clear colour is linear, and captured bytes are sRGB-encoded. `t.fill_region(g, x, y, w, h, bytes)` writes a rectangle of a texture (a glyph into an atlas) and traps on a rectangle outside it or a byte count that is not `w * h` texels.
- The render state a draw takes: a shader handle's `draw(V, F, instances, vertices, topology, blend, depth, cull)` takes `blend = gpu.Blend.{Opaque, Alpha, Additive, Premultiplied}` (the default `Opaque`; a blend's alpha channel blends as its colours do, so a target texture's alpha is the coverage accumulated, not the last fragment's) and `cull = gpu.Cull.{None, Back, Front}` (a front face winds counter-clockwise in clip space, as on every engine). `draw_indexed(V, F, indices = &buf, count, first, base, …)` draws through a `gpu.Buffer<u32>` made with `gpu.Usage.Index`; the vertex stage's `v` is then the index buffer's value plus `base`.
- Render targets, depth, and MSAA: `gpu.viewport(g, x, y, w, h)` and `gpu.scissor(g, x, y, w, h)` set the viewport and hardware scissor (pixels from the target's top left, y down; `viewport_reset` and `scissor_reset` restore the full target). `gpu.load(g, gpu.Load.Keep)` keeps the target's contents across passes instead of clearing. `gpu.target(g, &t)` redirects draws to a texture (`target_window` restores the window); `gpu.target_add(g, &t)` appends up to 4 colour attachments for multiple render targets (MRT, matching a fragment stage returning a `struct ... gpu` G-buffer). `gpu.target_depth(g, &depth)` attaches a readable `Format.Depth32F` depth texture alongside colour targets, `gpu.target_depth_only(g, &depth)` renders depth only (shadow maps, depth prepasses), and `gpu.target_depth_reset(g)` restores the internal depth buffer. `gpu.msaa(g, samples)` enables 2x or 4x multisample anti-aliasing with automatic resolve (`1` disables).
- Texture formats, mipmaps, and samplers: `gpu.Format` covers `F32x4`, `U8x4`, `F32`, `U32`, `R8` (one-byte `texture<u8>`), `F16x4` (RGBA16F HDR), `F16` (R16F), and `Depth32F` (readable 32-bit float depth). `gpu.texture_mipmapped(g, w, h, format)` allocates a full mipmap chain, `gpu.generate_mipmaps(&t, g)` builds all levels from level 0 on the GPU, and `gpu.sampler(g, gpu.Filter.{Nearest, Linear, Trilinear}, gpu.Wrap.{Clamp, Repeat, Mirror})` creates samplers (with `Filter.Trilinear` interpolating across mip levels).

### `std.mobile`

Use `mobile` for [Android](android.md#shared-mobile-apis) and
[iOS device services](ios.md#device-information-and-motion). Read device
information, battery and power state, orientation, brightness and motion.
Use `mobile.keep_screen_awake(true)` during an activity and pass `false`
to release it. Configure `[ios] motion_usage` for Core Motion. Both mobile
targets support [saving and restoring a snapshot](mobile.md#share-the-app).

### `std.win`

On [Android](android.md#write-native-code), `win.open` attaches to the
activity's window. Touches, primary pointer events, focus, density and
safe area share the mobile event API. `win.set_keyboard(&w, true)` requests
the soft keyboard. Committed input arrives as `Event.Text`. The activity
also implements `win.clipboard_get`, `win.clipboard_set`, `win.open_url`,
`win.set_title` and `win.set_status_bar`. Choreographer drives the executor
and `await dev.present()` yields to Android between Vulkan frames.

On [iOS](ios.md#write-a-uikit-driven-app), `win.open` attaches to one UIKit
scene. The first touch produces mouse events, and `win.touches` reports
all active contacts. `win.safe_area` gives the insets in drawable pixels.
Request keyboard input with `win.set_keyboard(&w, true)`. The display link
drives the full executor and `await dev.present()` yields to UIKit.

The desktop version of `std.win` (Tier 3) uses AppKit on macOS, Win32 on Windows and SDL 3.2+ on Linux. See [desktop backends and validation](desktop.md) for runtime dependencies, accessibility and platform limitations. On macOS (`app.macos.gyr`) that is AppKit, reached through the Objective-C runtime (`gpu.objc`), with the view, window delegate, and application subclasses made at run time and their methods written as `#[c_callback]` functions. On Windows (`app.windows.gyr`) it is Win32: a window class whose `WndProc` is a `#[c_callback]`, per-monitor DPI awareness, keys from set 1 scan codes (`win.win_key`, `scancodes.gyr`), UTF-16 text and clipboard, raw input for a locked pointer, XInput gamepads, the IMM32 candidate window, common dialogs, a menu bar with accelerators, and a Vulkan surface (`vkCreateWin32SurfaceKHR`). The events and the API are the same; `win.CTRL_SHORTCUTS` says a host's shortcuts are Ctrl's (Windows and Linux), and `win.wait_event(us)` waits for the next event of any window.

- `win.open(title, width, height) -> Result<Window, Error>` makes an affine `Window` (titled, closable, miniaturizable, resizable) whose content is a `CAMetalLayer`. The first window also makes the application: a regular app with a menu bar whose app menu has Quit (Cmd-Q). `w.close()` releases it all; `WINDOWS_MAX` (8) windows may be open at once.
- `Window` implements `gpu.Surface` (`metal_layer`, `pixels` in pixels as points times the backing scale; `vk_*` give 0), so `await gpu.open(&w)` draws into it.
- Events come out of a bounded per-window queue (`QUEUE_MAX`, 256, with moves, deltas, resizes, and scrolls merged and overflow counted by `win.dropped`) as a tagged `Event`: `Close`, `Quit`, `Resize { width, height, scale }`, `Focus(bool)`, `KeyDown { key, mods, repeat }`, `KeyUp { key, mods }`, `Text([u8; ..32])`, `Preedit { text: [u8; ..32], cursor: u8 }`, `MouseMove { x, y }`, `MouseDelta { dx, dy }`, `MouseDown`/`MouseUp { button, x, y, clicks, mods }`, `Scroll { dx, dy, precise }`, `ScaleChanged(f32)`, `Menu(u32)`, `Launch`, `AppearanceChanged`, `Access(AccessRequest)`, and `DropFile(u16)`. Positions and sizes are pixels from the content's top left.
- `Key` names a key by its place on the keyboard (a US layout's names) and comes from macOS virtual key codes (`win.mac_key`); the characters the user's layout makes, dead keys composed, arrive separately as `Text` through `interpretKeyEvents:` and the `NSTextInputClient` methods the view implements.
- An input method's marked text comes as `Preedit`: `setMarkedText:selectedRange:replacementRange:` pushes the text (at most `TEXT_MAX` bytes, cut at a character's boundary, by `win.push_preedit`) and where the caret is in it, and `unmarkText` and a commit (`insertText:`) push a `Preedit` of no text before the `Text`. `win.set_ime_rect(w, x, y, width, height)` says where the caret is, in pixels from the content's top left: `firstRectForCharacterRange:actualRange:` answers with that rectangle in screen coordinates (and fills `actualRange`), which is where the input method's candidate window goes.
- The clipboard, pointer, window modes, VSync, and gamepads: `win.clipboard_set(text)` and `win.clipboard_get(out) -> usize` read and write the general pasteboard's UTF-8 text (`NSPasteboard`, `public.utf8-plain-text`; what `clipboard_get` copies is cut at a character's boundary); `win.set_cursor(w, Cursor)` sets the pointer's shape (`NSCursor`), `win.set_cursor_visible(w, bool)` shows/hides it, and `win.set_cursor_locked(w, bool)` locks and disassociates the pointer for raw relative `Event.MouseDelta` movement; `win.set_fullscreen` / `win.set_borderless_fullscreen`, `win.set_min_size` / `win.set_max_size`, `win.set_size`, `win.set_icon`, and `win.set_vsync` (`CAMetalLayer.displaySyncEnabled`) control window presentation; `win.gamepad_count()` and `win.gamepad_state(index)` poll connected controllers via macOS `GCController`.
- `win.menu_add(menu_title, item_title, key, mods, id)` and `win.menu_add_separator(menu_title)` populate native menus on macOS, Windows and Linux desktops supporting AppMenu. On Linux, `gui.draw` supplies an in-window bar when the shell cannot display one. A click or accelerator delivers `Event.Menu(id)`. Linux renderers can also read the menu entries directly. See [application menus](desktop-os.md#menus).
- All desktop hosts provide `win.open_file_dialog`, `win.open_dir_dialog`, `win.save_file_dialog`, `win.confirm` and `win.ask`. Use `win.ask` when cancellation must be distinct from an explicit second action. `win.open_file`, `win.open_url`, `win.reveal`, `win.trash` and `win.notify` request desktop services. See [desktop services](desktop-os.md) for providers, launch events, per-user directories, IPC, window placement and appearance preferences.
- Dropping files onto a window queues `Event.DropFile(handle)`. Read the UTF-8 path with `win.drop_path(w, handle, out)` using a buffer of `DROP_PATH_MAX` bytes.
- `win.open_file_dialog_in(title, initial_dir, extension, out)` opens the native file picker in the requested folder and filters by one filename extension, given without a dot (for example `"json"`). Pass `""` for either option to keep its default. Like `win.open_file_dialog`, it returns the UTF-8 path length in `out`, or zero on cancellation.
- `w.poll()` takes a queued event without waiting; `await w.next()` parks the task until one comes and costs nothing while idle. With an executor, the executor's idle wait becomes AppKit's run loop (`os.runloop`, chosen at build time by `hal.host.app_loop()`): `nextEventMatchingMask:untilDate:inMode:dequeue:` plus `sendEvent:` (never `[NSApp run]`), with the kqueue a `CFFileDescriptor` source of that loop so that timers, sockets, and the GPU's fence thread end the wait too. `win.wake()` ends a wait from any thread.
- A resize keeps the layer's `drawableSize` and `contentsScale` in step (a move to a display of another scale included). During a live resize the view runs the executor's tasks from `setFrameSize:` so the frame is drawn inside the drag, and the layer presents with its Core Animation transaction (`presentsWithTransaction`, which `gpu.metal` honours), so content never stretches.
- On Windows the executor's idle wait is the thread's message queue (`os.msgloop`), the IOCP handle one of the objects `MsgWaitForMultipleObjectsEx` waits on; during a live resize or move a timer runs the executor's tasks inside Windows's modal sizing loop. `confirm` shows a `MessageBoxW` whose buttons a CBT hook gives the labels (widened to fit them), `set_vsync` picks the Vulkan swapchain's present mode (FIFO, or MAILBOX/IMMEDIATE without; `gpu.set_surface_sync`), and a frame's fence is waited for by a thread of each `Gpu`'s that posts the waiting task's completion to the port (`os.wake.posted`, `os.iocp.post`), so the executor runs other tasks and dispatches messages meanwhile. `test/hw/gpu/window_windows` is the example, with a `smoke` mode like the Mac's.
- On Linux, `app.host.gyr` and `std.win.sdl` provide Wayland and X11 windows, Vulkan surfaces, clipboard and cursor support, IME input, file drops and gamepads. Embedded targets get the shared queue, text, preedit and key code that `std/win/tests` checks under `gyr test std`. `test/hw/gpu/window` is the example, with a `smoke` mode that checks a captured frame's pixel, the events the window system's own posted events make (a dead key's `Preedit` among them), the clipboard (set, read back, the user's own text put back), the pointer's shapes and the rectangle an input method's candidate window goes to.

## Packages outside std (`lib/`)

Projects name packages in `[deps]` with `search = { lib = "search" }` or a path relative to the project manifest, such as `search = { path = "../lib/search" }`. `meson install` puts them in `share/gyr/lib` beside `share/gyr/std`. See the [toolchain guide](toolchain.md).

### WebAssembly targets and `hal.wasm`

The [WebAssembly backend](wasm.md) compiles Gyr programs for `wasm32` and `wasm32-wasi`. The [`hal.wasm` module](../std/hal/wasm/wasm.gyr) exposes linear memory page counts and growth, the heap base address, byte fills, and overlapping copies. `std.mem` and `std.mem.region` reuse released spans of linear memory. Stream I/O and supported `std.os` services use WASI Preview 1 imports. The runtime controls access to files through preopened directories.

### Sandboxed WebAssembly

[`lib/wasm`](../lib/wasm/README.md) validates and interprets WebAssembly binaries in Gyr on all desktop hosts. Set memory, call depth, stack and instruction limits before loading a module. Functions, blocks and loops support multiple values, including [SIMD vectors](../lib/wasm/SIMD.md) and [references](../lib/wasm/REFS.md). A VM can have [multiple memories](../lib/wasm/MEMORY.md), import tables and link [globals](../lib/wasm/GLOBALS.md) through a shared store.

[Linked instances](../lib/wasm/LINKING.md) can share live tables, globals, memories and function references. The [component linker](../lib/wasm/GRAPH.md) resolves nested and separately supplied components. Use `wasi.with_component` to retain state across a sequence of typed calls. [Async component calls](../lib/wasm/ASYNC.md) can yield or wait for subtasks, streams and futures. Use [`wasi.start_component`](../lib/wasm/GRAPH.md#component-starts-and-values) to pass typed inputs and read exported start values.

The default host disables imports. Embedders can explicitly grant [WASI Preview 1](../lib/wasm/WASI.md), [Preview 2 command and HTTP resources](../lib/wasm/PREVIEW2.md), [shared memory and native workers](../lib/wasm/THREADS.md) or their own functions. A [plugin host](../lib/wasm/HOST.md) describes its interfaces in WIT, keeps component instances alive and answers their calls with typed values, as the [plugin example](../examples/wasm_plugin/src/main.gyr) does. The [Rift bindings](../lib/wasm/HOST.md#rift-plugins) include lifecycle management, resource limits and individual import grants. The [command-line example](../examples/wasm_cli/src/main.gyr) calls a named export and prints each result, or runs a WASI command with `--wasi`, `--wasi2`, `--wasi-stdin` or `--wasi-threads`.

```sh
build/gyr build examples/wasm_cli -o build/wasm_cli
build/wasm_cli arithmetic.wasm add 17 25
./test/run.sh wasm
```

### `lib/archive`

[`lib/archive`](../lib/archive/README.md) reads and writes ZIP, ZIP64 and TAR in memory on native hosts and WebAssembly. Use `archive.next` to walk a backup, `archive.find` for one path, or `archive.build_index` and `archive.lookup` for repeated game asset loads. `archive.view` borrows stored bytes and `archive.read` copies or inflates a member under a caller-supplied size limit. Writers accept Unix permissions and modification times for distribution archives.

### Search, synchronization and reporting

| Package | Use | Requirements |
|---|---|---|
| [`lib/search`](../lib/search/README.md) | Index UTF-8 documents with Unicode case folding. Find exact or approximate substrings and highlight matches in the original text. | Gyr data stacks |
| [`lib/pdf`](../lib/pdf/README.md) | Write multi-page PDF reports, [invoices](../examples/invoice/src/main.gyr) and vector drawings with selectable Unicode text, OpenType shaping, [variable TrueType and CFF2 fonts](../examples/pdf_variations/src/main.gyr), CFF1 embedding and COLR or bitmap colour emoji. | Gyr data stacks |
| [`lib/raft`](../lib/raft/README.md) | Replicate a log, change voters by joint consensus and recover from snapshots. | Gyr data stacks. Optional durable store and authenticated UDP adapter for Linux and macOS. Enable `features = { net = ["tls"] }` for UDP. The [QUIC adapter](../lib/raft/quic/README.md) supports batched logs and resumable file snapshots on Linux and macOS. |
| [`lib/reticulum`](../lib/reticulum/README.md) | Reticulum packets, transport nodes, discovery, encrypted links, channels, scheduled transfers and shared Python RNS connections. | Packet and framing modules work on devices. Host endpoints use `net.tls` for cryptographic primitives. |
| [`lib/quic`](../lib/quic/README.md) | Pure Gyr QUIC v1 streams, mutual TLS, reconnect checkpoints and [authenticated peer links](../lib/quic/README.md#peer-links) via `quic.peers`. | Linux, macOS or Windows with the `net.tls` feature |
| [`lib/discord`](../lib/discord/README.md) | Build [Gateway bots](../examples/discord_ping/README.md), [signed HTTP applications](../examples/discord_interactions/README.md) and webhook integrations with commands, components and OAuth2. | Linux, macOS or Windows with `net.tls`. The optional voice provider uses libdave and libsodium. |
| [`lib/sqlite`](../lib/sqlite/README.md) | Query local datasets with prepared statements. Experimental SQLite subset with paged file storage on all three hosts. | Pure Gyr on Linux, macOS or Windows |
| [`lib/mysql`](../lib/mysql/README.md) | Pool MariaDB and MySQL connections, batch prepared writes, stream typed rows and BLOBs, and replicate row changes by GTID. | Pure Gyr with `features = { net = ["tls"] }` under `[std]` |
| [`lib/twitch`](../lib/twitch/README.md) | Build [Twitch bots](../lib/twitch/app.md) and overlays with Helix, OAuth, EventSub, typed commands, SQLite state and offline simulation. | Native hosts with `features = { net = ["tls"] }` under `[std]` |
| [`lib/postgres`](../lib/postgres/README.md) | Reuse connections, bind parameters, stream rows and cancel running queries. | Enable `features = { net = ["tls"] }` under `[std]` for SCRAM-SHA-256 and TLS |

Run `./test/run.sh search raft reticulum quic discord sqlite mysql postgres pdf twitch` for the package tests. The QUIC test uses ephemeral UDP ports and bundled test certificates. Discord uses local peers and needs no account or voice libraries. The PostgreSQL test creates a disposable cluster if server tools are available. Set `PG_BINDIR` to the directory containing `initdb`, `postgres` and `pg_ctl` if they are outside `PATH`. The MySQL test can start a disposable MariaDB or MySQL server. Set `MYSQL_BINDIR` to select its binary directory. No existing database is used.

Set `QUIC_GENERATIONS=10000` and `GYR_POSTGRES_REUSE=10000` for longer reconnect and session reuse runs. The [search benchmark](../bench/search/README.md) measures peak memory and query latency on a million synthetic shipment records and on repository text. Queries too short to retain a trigram at the chosen edit distance scan the live documents.

### `lib/gfx`

See [2D graphics](graphics.md) for vector paths and SVG icons, sprite sheets, font fallback, blur and compositing passes, and frame statistics.

The CPU font, text shaping and rasterization modules also work on [WebAssembly](wasm.md).

On Tier 3 hosts, `lib/gfx` is a 2D engine for GUIs and 2D games and the text layer under them, in Gyr with no external library (no CoreText, FreeType or HarfBuzz):

- `gfx.font` reads TrueType, CFF1 and CFF2 outlines, font collections, `cmap` formats 0, 4, 6, 12, 13 and 14, horizontal and OS/2 metrics, `kern` format 0 and GSUB types 1–8. Select a face with `font.parse(data, index)` or a variable instance with `font.instance(data, index, axes)`. Each `font.Axis` pairs a four-byte tag packed as a big-endian `u32` with an `f32` design coordinate. The reader applies `avar` mappings, `gvar` point interpolation, CFF2 blends and HVAR and MVAR deltas. `font.advance` uses horizontal metrics including HVAR. The PDF writer uses `font.instance_advance` to also account for phantom points in fonts without HVAR. The glyphs of the 128 ASCII code points are looked up once, when the font is parsed, so measuring and drawing ASCII text takes no `cmap` search for each character. Every read is bounds-checked: a malformed font gives an `Error`, never a trap. Fixed caps (`OUTLINE_POINTS_MAX`, `COMPOSITE_DEPTH_MAX`, `CFF_STACK_MAX`, `CFF_CALL_DEPTH_MAX`, …) give `Error.Limit` naming the cap. Legacy CFF1 `seac` accented glyphs return `Unsupported`.
- `gfx.raster` turns an outline into 8-bit coverage by signed-area accumulation (as font-rs and stb_truetype do), curves flattened to about 0.05 px, at one of `SUBPIXELS` (4) x offsets; `RASTER_DIM_MAX` (256) bounds a glyph. `raster.dump` prints coverage as ASCII art or hex (`test/gfx/dump`).
- `gfx.atlas` places glyphs on shelves in a texture and caches them by (face, glyph, size, subpixel offset): `CACHE_MAX` (4096) glyphs, `SHELVES_MAX` (512) shelves, `ATLAS_DIM_MAX` (4096) texels, least recently used eviction that spares what the last two frames drew.
- `gfx.mono` lays out monospace lines: cells of the primary font's advance, two for East Asian Wide code points, tab stops, a fallback font when the primary's `cmap` lacks a code point, and whole-pixel line height and baseline.
- `gfx.shape` lays out one line with `shape.line(a, b, size, utf8, dir, &mut glyphs)`. Each glyph carries its face, x, advance, direction and UTF-8 span. Unicode 17 bidi resolution includes explicit embeddings, overrides, isolates, paired brackets and mirroring. Choose `Dir.Auto`, `Dir.Ltr` or `Dir.Rtl`. The shaper uses Unicode script and joining data, Arabic and Syriac forms, Indic, Myanmar and Khmer syllable reordering, Hangul composition and Thai and Lao vowel handling. Substitution uses GDEF lookup filters, contextual rules and feature variations. `font.set_language` selects a LangSys tag. A run uses at most 64 lookups and a ligature or multiple substitution can combine or produce up to 16 glyphs. `shape.line_fonts` accepts an ordered fallback list. `shape.line_preferred` also accepts preferred face indices by UTF-8 byte offset. The PDF writer adds GPOS positioning to the shaped line. `shape.caret_x`, `shape.offset_at` and `shape.spans` go between a byte offset and an x on the line, for a caret, a click and a selection (a ligature's characters share its advance; a selection across a change of direction is more than one span). `shape.plain(font, utf8)` says whether a line is ASCII none of whose glyphs the face's GSUB may change: such a line takes the plain path, glyph by glyph, and every other line is shaped by `gfx.text`, `gfx.layout.measure_text` and `wrap` (and their fallback twins) and `gfx.paragraph`, which puts the lines of a paragraph written right to left against its right edge. `gfx.glyphs(r, a, b, size, x, y, &glyphs, color)` draws a shaped line.
- `gfx.layout` lays out proportional text beside it: `measure_text(font, size, utf8)` is the width of a run (each glyph's advance and the font's kerning, what `gfx.text` draws), and `wrap(font, size, utf8, max, &mut lines)` breaks a paragraph into `Line`s (`start`, `end`, `width`) at spaces, tabs and line breaks, leaving a word wider than `max` whole; it measures a line a word at a time from where the pen stood after the words before it (as `measure_text` would measure the whole line, to the bit), so a plain paragraph costs time in proportion to its length (one `gfx.shape` shapes has the line so far shaped again for each word). Each has a fallback twin, `measure_text_fb(a, b, size, utf8)` and `wrap_fb(a, b, size, utf8, max, &mut lines)`, that takes a second font: a code point the first font's `cmap` lacks is measured with the second's glyph (and the second's kerning, between two of its own glyphs), as `gfx.text_fb` draws it and as `gfx.mono` does for its cells. `face_glyph(a, b, cp)` says which face (0 the first, 1 the fallback) and which glyph a code point comes from.
- `gfx.xform` is the 2D affine `Transform` a camera is made of (`identity`, `translate`, `scale`, `rotate`, `rotate_about`, `then`, `apply`, `invert`, `stretch`) with the `sin` and `cos` it turns by (polynomials in f32 arithmetic, the same bits on every machine).
- `gfx` is the renderer: `new(&mut dev)`, then per frame `begin`, the shapes `rect`, `round_rect`, `border`, `turned_rect`, `shadow`, `circle`, `ring`, `ellipse`, `ellipse_lines`, `triangle`, `triangle_lines`, `regular_poly`, `regular_poly_lines`, `poly` (ear-clipped simple polygons), `poly_lines`, `line` (a capsule), `gradient`, the sprites `sprite`, `sprite_part` and `sprite_turned`, the text `text(font, size, x, y, utf8, color)` and its fallback twin `text_fb(a, b, size, x, y, utf8, color)` (a code point `a`'s `cmap` lacks is drawn with `b`'s glyph, so a CJK or symbol face beside the text face shows what the first has not), `glyph`, `paragraph` and `paragraph_fb` (wrapped text, with and without a fallback) and `mono_line` (a `gfx.mono` line), blend mode switching (`gfx.blend(Blend.{Opaque, Alpha, Additive, Premultiplied})`), and `end`, which draws every quad (`QUADS_MAX`, 65536 by default, configurable via `gfx.with_capacity`) in painter's order as instanced quads. Every shape is shaded by its signed distance in the fragment stage, so its edges are antialiased at any camera; glyph quads sample the atlas texel for texel; a sprite samples its `gpu.Format.U8x4` texture through a sub-rectangle, half a texel inside its edges, tinted and turned about a pivot. Colours and sprite texels are given as sRGB and blended in linear light (`gpu.srgb`).
- The frame's state is a clip stack and a camera: `push_clip(x, y, w, h)` cuts to the intersection with the clip in force (`CLIPS_MAX`, 64) and `pop_clip` takes it off; `camera(&transform)` makes the quads' coordinates the camera's units (`to_world` and `to_screen` convert a point either way). A batch is drawn when the frame ends, when the sprite texture changes (`texture(&tex)`) or when the camera does, so a frame is one draw call, or one per texture or camera.
- Beside the window: `target_size(w, h)` says how large the target is when it is not the window's own size (for example, when drawing to a texture or resizing after `gfx.begin`), `new_offscreen(&mut dev)` makes a renderer for a device with no window (its texels are linear light, as the fragment stage's colours are), `sprite_linear` and `sprite_linear_turned` draw a texture whose texels are linear already (what a target texture holds, which an sRGB sprite would darken twice), and `device(&mut r)` is the device itself, for what a frame does beside the renderer (presenting, a target, a shader block of the program's own).

- `gfx.testfont` builds its fonts in code: a TrueType face, a CFF face and the two as a collection, and `shaping(out, gsub)`, a face of boxes for `gfx.shape`'s tests (a ligature, Hebrew, Arabic's joining forms by GSUB or by presentation forms, brackets).
- `gfx.sysfont` discovers system and fallback faces. `text(&mut buf)`, `mono(&mut buf)` and `fallback(&mut buf)` borrow caller-owned storage. `is_builtin(&buf)` reports a test-font fallback. See [desktop text rendering](desktop-text.md) for discovery, mapped fonts, complex scripts and color emoji.
- `gfx.open_window(title, w, h)` (async) opens a window and its device together, closing the window again when the device cannot be made, as `Result<(Window, gpu.Gpu), gfx.Error>` (`Error.Window` carries `win.Error`). The renderer borrows the device. Call `gfx.close(r)` before moving the device into `gfx.close_window(dev, w)`.

`gyr test lib/gfx/tests` runs its tests natively (the font reader and its fuzzing of truncated and corrupted fonts, a GSUB among them, the rasteriser, a line's bidi levels and order, joining forms, ligatures and its carets, clicks and selections, the atlas, monospace and proportional layout, the transforms, and, on a Mac, system fonts). `test/gfx/run.sh` holds the coverage dump and a captured frame (msl and spirv) to their references. `examples/view` shows a source file in a `std.win` window with line numbers. Its glyph atlas is a `gpu.Format.R8` texture.

### `lib/canvas`

`lib/canvas` (Tier 3) is the thin layer that makes a frame of a window, a device and a clock, so that a shader in a window is a shader and a loop:

- `canvas.input` is a frame's mouse, keys, events and clock with no window and no GPU: `input.new(w, h, scale)`, then per frame `begin` (the frame's deltas start again), `feed(event)` and `tick(now_ns)`; `held`, `hit`, `released`, `text`, `button`, `next_event` read it. A frame's deltas (the mouse's movement, the wheel, the keys that went down or up, the text) last one frame.
- `canvas` is a `Core` (the device, two samplers, the frame's input, clock and `FrameUniforms`) plus a window: `await canvas.open(title, w, h)`, then per frame `canvas.frame(&mut c)` (takes the window's events, ticks the clock, fills the uniforms; false when the window asked to close), `await canvas.present(&mut c)`, and `canvas.close(c)`. `canvas.gpu(&mut c.base)` is the device itself, for a program's own buffers, textures, dispatches, targets, viewport and scissor; `canvas.uniforms(&c.base)` is what a shader binds as its frame (`size`, `motion`, `mouse`, `time`, `dt`, `frame`, `scale`, `buttons`), and `canvas.fill(&c.base, &mut u, w, h)` the same for a target of another size.
- `canvas.screen` is the built-in fullscreen triangle (`FULLSCREEN_VERTICES` = 3 vertices, `v` = 0, 1, 2 the corners `(-1, -1)`, `(3, -1)`, `(-1, 3)`), loaded once with `canvas.screen.load(canvas.gpu(&mut c.base))` and drawn by `canvas.blit` (texel for texel) or `canvas.blit_linear`: what puts a compute stage's or an offscreen pass's texture in the window. A fragment shader's own vertex stage is those six lines.
- `canvas.offscreen` is the same frame with no window: `headless(w, h)` makes a target texture, `frame`, `present` and `close` as in a window, and `target(&o)` is the texture a test reads back.

Call `canvas.request_screenshot(&mut c)` before presenting a frame and `canvas.screenshot_png(&mut c, path)` after capture. If no capture is ready, the latter requests one and returns false. `canvas.offscreen.screenshot_png(&mut o, path)` reads the current render target directly. Both preserve alpha. `canvas.write_png(path, w, h, pixels, bgra)` accepts RGBA or BGRA buffers. The PPM functions remain available.

`gyr test lib/canvas/tests` runs its tests natively (a frame's clock, mouse, keys, text and events). `test/canvas/run.sh` type-checks its three examples (`plasma`, a Shadertoy-style fragment shader; `compute`, a compute stage blitted by the fullscreen triangle; `feedback`, two targets that swap) and holds a headless canvas's frame, uniforms and blit to a golden on msl and spirv.

### `lib/game`

On [Android and iOS](mobile.md), `game.begin` samples multitouch gestures
and accounts for suspension. Use `game.touches` for individual contacts,
`g.gestures` for pinch and long press, and `game.safe_area` for HUD placement.
Call `game.haptic(&g, game.Haptic.Heavy)` for impact feedback.

See [2D game development](game.md) for action bindings, asset ownership, scene transitions, particles, 2D collision response, Tiled and LDtk imports, audio streaming, debugging and the sprite benchmark.

`lib/game` is a Raylib-style game layer on `std.win`, `std.gpu` and `lib/gfx`. Raylib's polling loop needs no closures, callbacks or vtables, which Gyr does not have: a program asks for its events and draws.

```gyr
var (w, dev) = await gfx.open_window("demo", 800, 600)?
var r = gfx.new(&mut dev)?              // the renderer: game draws through it
var g = game.new(r, &mut w)              // the window is the game's to poll
while game.begin(&mut g) {               // false when the window asked to close
    game.clear_background(&mut g, game.rgb(0x1E2127))
    if game.is_key_pressed(&g, Key.Space) { fire() }
    game.draw_circle(&mut g, game.mouse_pos(&g).0, 12.0, game.rgb(0xE06C75))
    await game.end(&mut g)               // draws the frame and presents it
}
game.close(g)
gfx.close_window(dev, w)
```

A game owns its renderer and borrows what the renderer borrows: the device stays the program's (a renderer holds a reference to it, and a struct cannot hold both), and so does the window, which a game with no window does not have. `new` therefore takes a renderer and cannot fail; `headless(renderer, &texture)` is the same game with a texture in place of the window (`gfx.new_offscreen`'s renderer, `gpu.read_texture` to read the frames back).

- `game.input` is a frame's keys, mouse and text with no window and no GPU, as Raylib's input functions ask for them: what is down now against what was down in the frame before, so `is_key_down`, `is_key_pressed` and `is_key_released` (and the three for a mouse button) need no per-event bookkeeping, and a key that went down and up inside one frame is neither. `mouse_pos`, `mouse_delta` and `mouse_wheel` last one frame, `text` is what was committed, and a `Focus(false)` event releases what was held (no key up comes for it). `key_bit` is the same table as `canvas.input`'s.
- `game.clock` is a frame's time: `tick(now_ns)`, `dt`, `time`, `frame`, frames per second over the last half second, and an optional fixed timestep (`set_fixed(dt)`, `steps()` for the whole steps a frame makes, at most `STEPS_MAX` = 8, and `alpha()` to blend the last two states).
- `game` is the frame around the renderer: `begin` takes the window's events (never waiting), polls gamepads, ticks the clock and starts the renderer's frame, returning false when the window asked to close (Raylib's `!WindowShouldClose()` and `BeginDrawing()` in one); `await end` draws the quads and presents. Raylib's names for the draws: `clear_background`, `draw_rect`, `draw_rect_lines`, `draw_circle`, `draw_circle_lines`, `draw_ellipse`, `draw_ellipse_lines`, `draw_triangle`, `draw_triangle_lines`, `draw_poly`, `draw_poly_lines`, `draw_polygon`, `draw_polygon_lines`, `draw_line`, `draw_texture`, `draw_texture_pro`, `draw_sprite_frame`, `draw_anim`, `draw_tilemap`, `draw_text` and `measure_text`; `load_texture` and `load_texture_bytes` load the first displayed frame of any `lib/img` format, turned upright by its stored orientation; `begin_blend_mode` / `end_blend_mode` switch blend modes; `set_font` gives the text a `gfx.font` font; `game.sprite` provides `Sheet`, `Anim`, and `Tilemap`. `begin_mode_2d(&camera.Camera2D)` / `end_mode_2d` make the coordinates a camera's (`to_screen`, `to_world`), `begin_texture_mode(&tex)` / `end_texture_mode` draw into a texture instead of the window (`draw_texture_linear` and `draw_texture_pro_linear` draw such a texture back: its texels are linear light, which an sRGB sprite would darken twice), and `renderer` and `device` are the rest of `lib/gfx` and `std.gpu` one call away (the device flushes the quads drawn so far, so a shader block of the program's own draws after them).

`gyr test lib/game/tests` runs its tests natively (the input sets, raw mouse delta and gamepads, the clock and fixed timestep, the 2D camera's transform, sprite sheets, animations and tilemaps). `test/game/run.sh` type-checks the [Night Relay](../examples/relay/README.md) collection and the original examples (`examples/bounce`, a top-down game with a camera, minimap render texture and HUD; `examples/arena`, a twin-stick/mouse-aimed neon arena shooter combining `std.math`, `lib/img`, `lib/audio`, `std.win` gamepads/fullscreen/VSync and `lib/gfx` blend modes and SDF shapes), builds and links `arena` on macOS, and holds a headless game's frame, camera, render texture, blend modes, ellipses/triangles/polygons, PNG texture loading, tilemap and input to a golden on msl and spirv.

### `lib/img`

`lib/img` (native hosts and WebAssembly) decodes QOI, PNG, APNG, GIF, WebP, [AVIF stills](#avif-still-images), BMP, TGA, JPEG (baseline and progressive) and JPEG XL in pure Gyr. It returns packed RGBA8 bytes, top row first, and has no external dependencies.

- `img.decode(bytes, &mut out)` and `img.load(path, &mut out)` detect the format (`img.detect`) and append RGBA8 pixels into `out`; `img.decode_as(bytes, format, &mut out)` skips detection. All three are atomic: on an error `out` is left as it was. They return an `img.Image` with `width`, `height`, `format`, `channels`, how many of the four channels carry information (1 grey, 2 grey and alpha, 3 colour, 4 colour and alpha), and `orientation`, the orientation (1–8) from JPEG `APP1`, PNG `eXIf`, WebP `EXIF` or JPEG XL image metadata, 1 when there is none. Decoding never turns the pixels, so `width` and `height` are always those stored; `img.orient(info, &mut pixels)` turns them upright in place (the transform of Pillow's `ImageOps.exif_transpose`) and returns the upright `Image`, whose width and height swap for orientations 5-8. `img.info(bytes)` reads that same `Image` from the headers alone, without decoding or allocating pixels (to size a texture, refuse an image over the limits with `Limit` before decoding it, or list files); a file it accepts can still fail to decode, and for BMP and TGA the channel count can include unused spare bytes or potential RLE gaps. JPEG header inspection reads through the markers before the first scan, including EXIF after the frame header.
- `img.common` holds what the codecs share: the one `img.Error`, `img.Format`, `img.Image`, the limits `DIM_MAX` (8192 per side) and `PIXELS_MAX` (16M pixels), and byte readers. Each decoder validates fallible input before appending pixels directly to the caller’s buffer. Orientation uses constant scratch space for flips, half turns and square images, and one bit per pixel for rectangular transposes and quarter turns.
- `img.qoi` decodes and encodes Quite OK Image (QOI) files (3- and 4-channel, all opcodes, end-marker check).
- `img.png` decodes PNG files (color types 0/2/3/4/6, bit depths 1/2/4/8/16, `PLTE`, `tRNS`, `eXIf` orientation, all 5 scanline filters, non-interlaced and Adam7 interlaced, CRC-32 validation via `std.math.crc32`, zlib streams via `std.encoding.flate`). `png.encode(&mut z, width, height, rgba, &mut out, level)` writes one: the smallest colour type that holds the pixels exactly (indexed at 1, 2, 4 or 8 bits with `PLTE` and `tRNS` for at most 256 colours, unless the image is opaque grey of more than 16 levels; otherwise 8-bit grey, grey and alpha, RGB or RGBA), unfiltered indexed lines and, for the others, each line's filter chosen by libpng's least-sum-of-magnitudes heuristic, one `IDAT` deflated at `level` (0-9) with the caller's `flate.Deflater<W>`, no interlacing and no ancillary chunks. `img.encode_png` is that at `flate.LEVEL_DEFAULT` with a 32 KiB window kept in a static (192 KiB, one per thread).
- `img.bmp` decodes Windows bitmaps (OS/2 core, INFO, V2-V5 headers; 1/4/8-bit palettes; 16/24/32-bit with `BI_RGB`, `BI_BITFIELDS` and `BI_ALPHABITFIELDS`; RLE8 and RLE4, whose skipped pixels are transparent; bottom-up and top-down rows).
- `img.tga` decodes Truevision TGA (colour-mapped, true-colour and grey, raw and RLE; 15/16/24/32-bit colour, 8-bit grey and 16-bit grey with alpha; every origin corner). TGA has no magic number, so `img.detect` tries it last and accepts only a fully consistent header.
- `img.jpeg` decodes baseline, extended sequential and progressive Huffman JPEG (SOF0, SOF1, SOF2) with 8-bit samples: grey, YCbCr and RGB (chosen by JFIF, Adobe `APP14` or component ids, as libjpeg does) and CMYK or YCCK (Adobe's inverted polarity, converted to RGB as Pillow does), any integral subsampling, interleaved and non-interleaved scans, spectral selection and successive approximation, 8- and 16-bit quantisation tables, and restart intervals. Its output matches libjpeg's default decode bit for bit (the accurate integer IDCT, fancy upsampling and fixed-point YCbCr conversion); the one exception is a progressive file whose scan script leaves low-frequency coefficients unrefined, which libjpeg smooths and `img.jpeg` decodes as sent. A progressive image holds every block's coefficients until its last scan, 2 bytes per sample (about 100 MB for a 4:4:4 image of `PIXELS_MAX` pixels). Lossless, hierarchical and arithmetic-coded JPEG and 12-bit samples are `Unsupported`.
- `img.jxl` reads JPEG XL Modular and VarDCT data in raw codestreams and containers (`jxlc` or ordered `jxlp` boxes). `img.decode` returns the first displayed canvas after applying any reference frames, patches and blending. `jxl.decode_preview(bytes, &mut out)` returns an optional `Image` and appends the embedded preview when present. Both preserve the stored orientation.
- BMP and TGA keep explicitly marked alpha even on fully transparent images. A spare all-zero channel in a 32-bit BI_RGB bitmap or a TGA without declared attribute bits decodes as opaque.

#### Writing images

`img.encode_png`, `img.encode_apng`, `img.encode_gif`, `img.encode_webp`, `img.encode_avif`, `img.encode_qoi`, `img.encode_bmp`, `img.encode_tga` and `img.encode_jxl` all take `(width, height, rgba, &mut out)`. They append bytes on success and leave the output unchanged on error. Empty images and short input buffers return `BadHeader`. Oversized images return `Limit`. BMP uses a top-down V4 header with RGBA bit masks. TGA writes uncompressed 32-bit pixels with a top-left origin.

`img.encode_webp_lossy(width, height, rgba, &mut out, quality)` writes lossy VP8 colour with exact 8-bit alpha. Quality is a `u8` from 0 to 100. Higher values retain more detail and usually produce larger files. Even at 100 the encoder uses 4:2:0 chroma subsampling and quantization. Use `img.encode_webp` for lossless RGBA8, including colours under transparent pixels.

`img.encode_jpeg(width, height, rgba, &mut out, quality, sampling)` writes baseline JFIF with one interleaved YCbCr scan. Quality is 1–100. Pick `img.Subsampling.Yuv444` for full chroma resolution, `Yuv422` for half horizontal resolution or `Yuv420` for half resolution on both axes. JPEG ignores alpha. Composite onto a background first when transparency matters.

`img.save_png(path, w, h, rgba)`, `img.save_qoi(path, w, h, rgba)` and `img.save_jxl(path, w, h, rgba)` encode before opening the destination. An I/O error returns `Error.Io` and can leave a partial file. `img.save_png_bgra` takes BGRA input without a full-image channel swap.

#### AVIF still images

`img.encode_avif(width, height, rgba, &mut out)` writes a lossless 8-bit [AVIF](https://aomediacodec.github.io/av1-avif/) still. It preserves all four channels, including RGB under transparent pixels. `img.encode_avif_lossy(width, height, rgba, &mut out, quality)` quantizes colour. Quality ranges from 0 to 100 and values above 100 return `BadHeader`. Use the lossless writer when exact colour matters. Both writers use full-range 4:4:4 RGB with the identity matrix and add a separate lossless monochrome alpha item only when needed.

```gyr
var pixels: [u8; >..] = []
let stored = img.decode(bytes, &mut pixels)?
let upright = img.orient(stored, &mut pixels)
var avif: [u8; >..] = []
img.encode_avif_lossy(upright.width, upright.height, &pixels, &mut avif, 80)?
```

`img.detect` recognizes the `avif` and `avis` file brands. `img.info` reads the primary item’s stored dimensions, channel count, auxiliary alpha and `irot` / `imir` orientation without decoding AV1. A successful probe does not guarantee that the image can be decoded. `img.decode` reads the primary still. `img.decode_animation` treats a supported still as one frame with a zero delay.

The same pure Gyr codec runs on native hosts and WebAssembly. Its current subset covers the following features.

- Each image item occupies one local extent in the file or in `idat`. The AV1 stream uses a reduced still-picture sequence header, one frame OBU and one tile. Width is limited to 4096 pixels and height to 8192. The area may be at most 9,437,184 pixels after rounding both dimensions up to superblock boundaries (64 or 128 pixels, always 64 for the writer).
- The decoder handles 8-bit monochrome, 4:2:0 and 4:4:4, including lossless and quantized intra blocks, directional and smooth prediction, chroma from luma and deblocking. It converts full- or limited-range YCbCr using the signalled BT.601, BT.709 or BT.2020 non-constant luminance matrix, defaulting to BT.601. It also reads full-range identity RGB. It does not apply ICC profiles or HDR tone mapping.
- Image sequences, grids, premultiplied alpha, 4:2:2, high bit depths, multiple tiles, segmentation, quantizer deltas, palette and filter-intra modes, intra block copy, super-resolution, CDEF filtering, loop restoration and film grain are outside the subset. Unsupported coding features can return `Error.Unsupported`. A failed decode leaves the output unchanged.

The AV1 tables and parts of the codec are adapted from [dav1d 1.5.1](https://code.videolan.org/videolan/dav1d/-/tree/1.5.1) under its [BSD license](../lib/img/src/avif/av1/LICENSE).

#### Animated images

`img.decode` and `img.load` return the first displayed frame. To read every frame of a GIF, APNG, WebP or JPEG XL, use `img.decode_animation`. For example, this converts an animation to lossless WebP.

```gyr
var rgba: [u8; >..] = []
var ms: [u32; >..] = []
let a = img.decode_animation(bytes, &mut rgba, &mut ms)?
var webp: [u8; >..] = []
img.encode_animation(img.Format.Webp, a.image.width, a.image.height, &rgba, &ms, a.loops, &mut webp)?
```

Each entry in `ms` is a delay in milliseconds. Its matching frame occupies `width * height * 4` consecutive bytes of `rgba`, with subframes, blending and disposal already applied. `a.loops` counts total plays, with zero meaning forever. A still image gives one frame with zero delay. Both arrays keep their original contents on error. Use `img.jxl` directly for exact JPEG XL ticks and timecodes.

`img.encode_animation` accepts `Format.Gif`, `Format.Apng`, `Format.Webp` and `Format.Jxl`. GIF, APNG and WebP allow up to 65,536 frames and 256 MiB of decoded canvases per sequence. Unrepresentable durations and play counts return `Error.Limit`.

- `img.gif` reads GIF87a and [GIF89a](https://www.w3.org/Graphics/GIF/spec-gif89a.txt), including interlaced frames, local palettes and Netscape loop counts. The GIF89a writer rounds delays to 10 ms and treats alpha below 128 as transparent. It preserves colours that fit a 256-entry palette per frame, reserving one entry in every frame if the sequence uses transparency. It falls back to a 6 × 7 × 6 RGB palette when necessary.
- `img.apng` reads [animated PNG](https://www.w3.org/TR/png-3/) with the same sample depths, palettes and interlacing as PNG. It skips a separate poster during playback. Use `img.png.decode` to read the default image. The writer emits lossless RGBA8 with the first frame as the default image. `img.encode_apng` writes one frame.
- `img.webp` reads [WebP](https://www.rfc-editor.org/rfc/rfc9649.html) with lossy [VP8](https://www.rfc-editor.org/rfc/rfc6386.html) or lossless VP8L frames, alpha and EXIF orientation. `img.encode_animation(Format.Webp, …)` uses lossless VP8L. For lossy colour with exact alpha, call `img.encode_webp_animation_lossy(w, h, rgba, ms, loops, &mut out, quality)`. The same 0–100 quality value applies to every frame. WebP stores up to 16,777,215 ms per frame and up to 65,535 plays. Parts of the decoder are adapted from [Go's image packages](https://pkg.go.dev/golang.org/x/image@v0.30.0/vp8) under their [BSD licence](../lib/img/src/webp/LICENSE).

#### JPEG XL

`img.encode_jxl` writes a lossless Modular codestream, preserving even colours under transparent pixels. The encoder estimates the cost of coding sampled rows to choose a predictor. For high-entropy input it can select an eight-bit literal code to avoid expanding the pixel data.

`img.encode_jxl_lossy(w, h, rgba, &mut out, distance)` writes XYB VarDCT with lossless alpha. Smaller distances in the range 0.1–15 retain more detail. Both lossy encoders search square, rectangular and sub-block transforms up to 64×64 using estimated coding cost and masked reconstruction error. They adapt quantization and chroma prediction to local content. On images with at least 16 blocks they use context-dependent range ANS coding for AC coefficients. Larger images can also signal custom coefficient scan orders. The one-pass encoder selects the edge-preserving filter strength for each block by comparing reconstructed pixels with the source.

`img.encode_jxl_perceptual(w, h, rgba, &mut out, distance, iterations)` also considers neighbouring filter choices and scores the reconstructed floating-point RGB samples with Butteraugli. It refines quantization using the local error map. The encoder reconstructs each candidate directly from its quantized coefficients before entropy coding. It keeps the smallest candidate that meets the distance target, or the lowest measured distance if none meets it. Alpha is stored losslessly. Choose 0–4 refinements. Two is a useful starting point. With refinement enabled, the encoder can reuse up to 48 MiB of filtered input samples and 64 MiB of reference frequency data between passes. These caches are in addition to the working buffers. Larger inputs recompute uncached data.

```gyr
var encoded: [u8; >..] = []
let report = img.encode_jxl_perceptual(w, h, &rgba, &mut encoded, 1.0, 2)?
```

The returned `img.Optimization` reports `initial_distance`, the selected `distance` and the total `passes` including the initial search. The encoder selects the smallest candidate meeting the distance target. If none meets it, the candidate with the lowest measured distance wins. The SDR comparator scores RGB at 80 nits. When either side is shorter than eight pixels it returns zero and refinement is skipped. Automatic selection searches through 64×64. The low-level `img.jxl.writer.encode_fixed` accepts all 27 strategies through 256×256. Choices, sizes and measured distortion can differ from libjxl at the same distance.

`img.transcode_jpeg_to_jxl(jpeg, &mut out)` and `jxl.transcode_jpeg(jpeg, &mut out)` preserve quantized JPEG coefficients and write a reconstruction record. Recover the exact input with `jxl.reconstruct_jpeg(&out, &mut jpeg_bytes)`. This accepts 8-bit Huffman-coded sequential and progressive grey and YCbCr JPEGs with sampling factors of one or two, plus unsubsampled RGB. It preserves restart markers, scan order, padding and metadata, including EXIF, XMP and ICC. CMYK, arithmetic coding, changing restart intervals, redefined quantization tables and layouts outside the reconstruction format’s limits are unsupported. The encoder checks that the reconstruction record and coefficients reproduce the input before appending any bytes.

Use `img.jxl` for animation, containers and embedded profiles.

```gyr
var canvases: [u8; >..] = []
var times: [jxl.Timing; >..] = []
let animation = jxl.decode_animation(bytes, &mut canvases, &mut times)?
let stride = 4 * animation.image.width as usize * animation.image.height as usize
let first = &canvases[0..stride]
```

- `decode_animation` appends one full straight RGBA8 canvas per displayed frame and one `Timing` with `duration` and `timecode`. The time base is `ticks_num / ticks_den` ticks per second. A still yields one canvas. The decoder buffers the entire animation so that errors leave both outputs unchanged.
- `jxl.encode_animation(w, h, rgba, durations, ticks_num, ticks_den, loops, &mut out)` writes a lossless animation from consecutive full canvases. Each replaces the previous one. Supply one duration in ticks per canvas. Only the last may be zero. Zero loops means infinite repetition.
- `jxl.wrap(codestream, exif, xmp, &mut out)` adds a container with optional TIFF and XMP packets. Pass an empty slice to omit either. `jxl.boxes(bytes, &mut boxes)` appends `jxl.Box` entries with four-byte `tag` and payload range `start..end`. Use `jxl.box_payload(bytes, box, &mut out)` to read the payload and return its tag. This expands Brotli-compressed `brob` boxes. For a JPEG transcode with reconstruction data, `jxl.reconstruct_jpeg(bytes, &mut out)` restores the original JPEG byte stream.
- `jxl.decode_float(bytes, &mut samples, &mut frames)` appends all displayed canvases in stored orientation and returns `img.jxl.header.Metadata`. Each pixel contains one grey or three RGB samples followed by all extra channels in file order. Samples retain associated alpha and can fall outside 0–1. Each `jxl.FrameInfo` holds the duration, timecode and name. `jxl.preview_float(bytes, &mut samples)` returns optional preview metadata.
- `jxl.icc_profile(bytes, &mut profile)` extracts an embedded ICC profile and returns whether one was present. `jxl.color_profile(bytes, original, &mut profile)` also generates profiles for enumerated encodings. Pass `true` for the original profile or `false` for the float output profile. XYB files with embedded ICC, wide gamut or HDR can yield extended linear sRGB.
- The ordinary RGBA8 decoder renders XYB as sRGB and keeps other RGB and grey values in their source encoding. For colour-managed straight-alpha sRGB use `jxl.decode_srgb(bytes, &mut rgba8)` or `jxl.decode_u16(bytes, &mut rgba16)`. These return the first canvas, apply relative colorimetric conversion with black point compensation and render spot colours. The ICC reader supports RGB, grey and inverted CMYK input, matrix and curve profiles, lookup tables and multi-process pipelines up to four channels. Spectral and named-colour profiles are unsupported.
- `jxl.encode_icc(w, h, rgba, profile, &mut out)` embeds the supplied RGB or grey ICC profile in a lossless RGBA8 stream. Provide pixels already encoded in that colour space. Grey profiles require equal R, G and B values.
- `jxl.encode_u16(w, h, rgba16, &mut out)` and `jxl.encode_float(w, h, rgba32f, &mut out)` write lossless Modular RGBA with straight alpha and sRGB colour encoding.

The image size limits above apply. JPEG XL also limits extra channels to 16, Modular samples to 80 million, and each ICC profile or expanded Brotli box to 256 MiB.

The pure Gyr port follows the [JPEG XL reference implementation](https://github.com/libjxl/libjxl/tree/191cf7e134add38459a460624ddb5fe7a16a176c/lib/jxl). Run `./test/run.sh img` for the image, JPEG XL, metadata, transform, Butteraugli, perceptual encoding and JPEG transcode suites. The optional [conformance check](../lib/img/jxl/conformance/README.md) runs the upstream Level 5 and 10 manifests. The [interoperability check](../lib/img/jxl/interop/README.md) compares RGBA8 output and Gyr-written files with `djxl`.

The benchmark and JPEG XL interoperability and conformance adapters use `opt = "speed"` in the `[target]` section of their manifests. Use the same setting in applications to enable the host speed optimizations.

Run `sh bench/img/jxl.sh` for single-threaded lossless throughput on flat, gradient and noise inputs. Add `build/gyr /path/to/photo.png` to include a 1024×1024 crop and a VarDCT comparison. The script uses five timed repetitions, `cjxl` effort 1 for lossless, effort 7 at distance 1 for VarDCT, and `djxl` for the same compressed input as Gyr. Lossy encoders can produce different sizes and distortion at a given distance. If installed, `butteraugli_main` measures both photo outputs. Set `JXL_PERCEPTUAL=1` to compare two refinements with `cjxl` effort 8 on the same crop. A third argument naming an original JPEG adds a lossless recompression benchmark and a byte-for-byte reconstruction check. The JPEG timings include process startup and file I/O for both encoders because `cjxl` omits internal timing for this operation. Set `JXL_MIN_SPEED=1` to fail the benchmark when any operation is slower than libjxl.

For decode-only comparisons, run `sh bench/img/jxl-decode.sh build/gyr file1.jxl file2.jxl` with still, normally oriented sRGB images. The script runs both decoders on each file twice in opposite order, reports the geometric mean of ten timed decodes per implementation, and checks RGBA8 output against `djxl` outside the timed interval. Set `JXL_MIN_SPEED=1` to require parity on each input.

For a strict comparison, supply all three arguments and set `JXL_PARITY=1`. This requires `butteraugli_main` and includes both lossy encoders. Each operation must reach libjxl’s speed, each encoded file must be at most as large, and both Butteraugli peak and 3-norm must be no higher for each lossy mode. The script prints the individual misses and exits with a nonzero status if any check fails. Results depend on the input, processor and tool versions.

#### Pixel operations

`use img.ops` for caller-owned top-down RGBA8 buffers. Functions that take a growing output append to it. `transform`, `over` and `premultiply` modify their destination in place.

```gyr
var pixels: [u8; >..] = []
let stored = img.load("photo.jpg", &mut pixels)?
let up = img.orient(stored, &mut pixels)
var small: [u8; >..] = []
let size = ops.thumbnail(up.width, up.height, &pixels, 256, 256, &mut small)?
img.save_png("thumb.png", size.width, size.height, &small)?
```

- `ops.resize(w, h, src, new_w, new_h, filter, &mut out)` takes `ops.Filter.Nearest`, `Bilinear` or `Area`. Bilinear and area weight colour by alpha, then return straight RGBA. Filtering uses the supplied byte values without a colour-space conversion. `thumbnail` fits the bounding box using area filtering and preserves aspect ratio to the nearest pixel without enlarging.
- `ops.crop(w, h, src, x, y, width, height, &mut out)` uses a top-left origin and rejects rectangles outside the source. `ops.transform(w, h, &mut pixels, op)` returns the new `ops.Size`. The `ops.Transform` variants are `FlipHorizontal`, `FlipVertical`, `Rotate90`, `Rotate180`, `Rotate270` (clockwise) and `Transpose`.
- `ops.over(&mut dst, src)` composites matching straight-alpha slices. `ops.premultiply(&mut pixels)` multiplies RGB by alpha. `ops.convert(src, input_channels, output_channels, &mut out)` converts between grey (1), grey-alpha (2), RGB (3) and RGBA (4), using BT.601 luma and supplying opaque alpha where absent.

Run `gyr test lib/img/tests` for the codec and operation tests. `sh bench/img/run.sh` measures throughput and peak resident memory in separate processes for PNG encoding, decoding and EXIF rotation. `LARGE=1 sh bench/img/run.sh` also verifies incompressible 4096×4096 RGBA round trips at levels 0 and 6.

### `lib/audio`

`lib/audio` (Tier 2) uses AAudio on Android, AudioQueue on iOS and macOS, waveOut and waveIn on Windows and [SDL 3.2+](desktop.md) on Linux. The mixer produces 44.1 kHz stereo floats.

- `audio.wav` decodes RIFF/WAVE files (PCM 8/16/24/32-bit and IEEE float 32-bit, mono or stereo) into interleaved `f32` samples and encodes 16-bit PCM WAVs.
- `audio.mixer` is a pure Gyr 32-voice resampling software mixer with linear interpolation, volume, pitch shifting, stereo panning, looping, pause/resume, and a dedicated music channel.
- `audio` wraps device output (`audio.open`, `audio.load_wav`, `audio.load_wav_bytes`, `audio.load_pcm`, `audio.unload`, `audio.play_sound`, `audio.play_sound_ex`, `audio.play_music`, `audio.set_volume`, `audio.set_pitch`, `audio.set_pan`, `audio.set_looping`, `audio.set_master_volume`, `audio.close`) and links `AudioToolbox` automatically on macOS via `[c.macos] shared` (`winmm` on Windows via `[c.windows] shared`, `libSDL3.so.0` on Linux via the host manifest). Sample memory is managed by a coalescing free-list pool (reclaimed on `unload`), and `load_pcm` copies sample data outside the device lock before publishing the clip.
- `audio.codec` reads and writes mono or stereo FLAC, MP3, Ogg Vorbis and Ogg Opus. `audio.music` streams these formats with resampling and looping. All four codecs are written in Gyr. See [compressed audio](game.md#compressed-audio) for format limits and examples.
- On iOS and desktop, `audio.record` captures the default microphone as mono 44.1 kHz floats. Read samples without blocking and check for overflow with `record.dropped`.
- `audio.set_effects` controls saturation, a low-pass filter and stereo echo on the master mix. `audio.effects` can also process stereo blocks offline. See [recording and effects](game.md#recording-and-effects).
- `audio.stream` reads PCM16 WAV tracks incrementally. For a custom decoder, feed interleaved stereo floats through `audio.queue_pcm` and check `audio.queued` for the pending sample count. See [streaming and playback](game.md).

### `lib/gui`

On [Android](android.md#build-a-touch-interface) and [iOS](ios.md#widgets-and-touch-input), `gui.app.run` handles
density, safe areas, the keyboard and touch scrolling. The host adapts
to rotation and split screen. For layout breakpoints, compute the usable
width with `let (width, _) = gui.content_size(ui)` and divide by `ui.tree.scale`.
`ui.safe` reports the four insets in drawable pixels.

`lib/gui` is a GUI layer on `std.win`, `std.gpu` and `lib/gfx`. Gyr has no heap allocator and no dyn trait objects, so there is no OOP widget tree: a frame's widgets are a flat, bounded array of boxes and what each widget keeps between frames is an entry of a small fixed table keyed by its id. A frame takes two passes.

```gyr
var ui = gui.new()
loop {
    gui.frame(&mut ui, &font, w, h, scale)      // pass 1 begins
    let side = gui.col(&mut ui, gap)            // containers: open ... end
    let add = gui.button(&mut ui, "add")        // a widget: its id
    let name = gui.text_input(&mut ui, "name")
    gui.end_of(&mut ui, side)                   // (or gui.end: the innermost)
    gui.arrange(&mut ui)                        // pass 1 ends: the rectangles
    draw.frame(&mut ui, &mut r)                 // pass 2: the input, then the frame
    if gui.clicked(&ui, add) { ... }            // what a widget answered
    await dev.present()
}
```

A window's program writes the frame's start and end as one call each (`gui.draw.begin` and `gui.draw.end`, below).

- `gui.layout` is the boxes of a frame and pass 1. `Size` is how a box is sized on an axis (`Fit` to its content, `Fixed` pixels, `Grow` into a share of what its parent has left, by weight), `Style` is what a box is declared with (direction, sizes, padding, gap, cross-axis alignment, and how it is drawn), `Box` is a node of the flat array (`NODES_MAX`, 2048, with the frame's own root box), and `Tree` holds them with the labels they carry (`TEXT_MAX`, 32768 bytes), the containers that are open (`DEPTH_MAX`, 48), and deferred overlay roots (`OVERLAYS_MAX`, 64). `measure` works out each box's content size children first, `arrange` hands out the rectangles parents first, across before down: the widths, then the content measured down again now that they are known (the lines a wrapping row breaks into, a wrapped label's lines), then the heights. A `Fit` child never grows past its container's content box. A box has a least and a most on each axis (`min_w`, `min_h`, `max_w`, `max_h`; the least wins): a `Grow` box held at one leaves what its share would have been to the other `Grow` boxes beside it, as CSS resolves flexible lengths. A row that wraps (`layout.flow(gap)`, or `wraps()` on a style; `gui.flow(ui, gap)`) puts a child that does not fit after the ones before it on a new line, its `Grow` children sharing what their own line has left. A grid (`layout.grid(cols, gap)`, `gui.grid(ui, cols, gap)`) fills its columns a row at a time: a column is as wide as its widest child and a row as tall as its tallest, a column (or row) holding a `Grow` child takes a share of what the grid has left, and a child sits at the start of its cell across and at the grid's `align` down (`GRID_COLS_MAX`, 32 columns, more counted as dropped and named by the report). What does not fit is counted as dropped, never a trap. A style is written as a chain from `layout.row(gap)`, `layout.col(gap)` or `layout.style()`, each step changing one thing: `grow()` (both axes), `grow_w()`, `grow_h()`, `fixed_w(px)`, `fixed_h(px)`, `padded(p)`, `padded_xy(x, y)`, `spaced(gap)`, `centered()`, `filled(color)`, `rounded(r)`, `bordered(color, w)`, `clipped()`, `min_w(px)`, `min_h(px)`, `max_w(px)`, `max_h(px)` and `wraps()` (`gui.open(&mut ui, &layout.col(gap).grow().padded(pad))`). The common containers come ready made: `gui.fill_col(ui, gap)` and `gui.fill_row(ui, gap)` fill what their parent has left, `gui.pane(ui)` does that as a column with the theme's padding and gap, and `gui.flex(ui)` is empty space that takes what its container has left along its direction, putting what follows at the far end.
- `gui.state` is the retained state: an `Entry` (hover, pressed, clicked, changed, focused, boolean/open flags, selected index, slider/drag/scroll/split/HSV values, a text widget's text up to `state.TEXT_MAX` = 1024 bytes, caret, and selection, what those flags have eased to for drawing — `hover_a`, `press_a`, `on_a`, `open_a` — a value of the program's own (`tween`), and a scroll area's speed and wheel run for its inertia) in a fixed table of `STATE_MAX` (512) entries keyed by widget id (found through an open-addressed index of `state.INDEX_SLOTS` (2048) slots that `state.slot` keeps in step, so `state.find` and `state.get` look at a slot or two, also for a box that has no entry), plus an `UNDO_MAX` (8) undo/redo stack for the focused text widget. An id comes from the container a widget is in, what kind of widget it is and what it is called (`state.id_of` over the parent's seed, the `Kind` and the label: `layout.key_of`); the place among its siblings counts only to tell apart like widgets of one kind and one label in one container (the second "OK" button), so a label put in front of a text field, or a section folded open above a slider, leaves their state where it was. `gui.push_id` / `gui.pop_id` give a list of like widgets ids of their own, and `layout.next_id(tree, kind, label)` says what id the next widget declared would get. A full table takes the least recently seen entry's place, counted as dropped. Every count of what was dropped is the frame's: `gui.dropped` is what the last frame did not fit, and `gui.report(ui, &mut out)` appends a line for each problem of the frame, naming the cap it ran into (`layout.NODES_MAX`, `layout.TEXT_MAX`, `layout.DEPTH_MAX`, `layout.OVERLAYS_MAX`, `layout.GRID_COLS_MAX`, `state.STATE_MAX`, `input.OPS_MAX`, `input.TEXT_MAX`), with containers opened and not closed (each named, innermost first, by its kind and label, or the first labelled widget it holds, and the containers it is in: `Box holding Label "Fill Mode", in Scroll in Panel "Inspector"`), `gui.end` called with nothing open, and `gui.end_of` calls that did not name the innermost container. `gui.end_of(ui, id)` closes the container whose id its open (`open`, `row`, `col`, `panel`, `scroll`, `split`, `pane`, `table_begin`, `table_body`, `table_row` ...) returned: when a container opened inside it was left open, that one is closed with it and the report names both, so an unbalanced frame says where it went wrong and the containers after it stay where they belong; an id that names no open container closes nothing. In a debug build (`std.build.DEBUG`), `gui.arrange` writes the report to stderr whenever it differs from the frame before's, and a query that reads a flag pass 2 sets (`clicked`, `hovered`, `active`, `changed`, `any_changed`, `table_sort_changed`) asked before pass 2 answered the frame says so on stderr, once for each widget and query, naming the widget: `gui.frame` cleared what it reads, so it answers false until `gui.interact`, `gui.draw.frame` or `gui.interact_end` has run. An `open` dropped past `DEPTH_MAX` or `NODES_MAX` is owed its `end`, which closes nothing (its id is 0, which `end_of` takes the same way), so that the containers around it stay as they were.
- `gui.input` is a frame's mouse, keys, committed text and preedit, fed from `std.win`'s events (`feed`) or from `lib/game`'s per-frame input (`feed_game`); the keys and the text are kept in the order they came, so a Backspace between two typed characters lands between them. `gui.theme` holds the colours (as written, made linear when drawn) and scaled metrics: `theme.dark(scale)` and `theme.light(scale)` (`gui.new()`, `gui.new_light()`, `gui.with_theme(t)`, and runtime switching with `gui.set_theme(&mut ui, gui.THEME_DARK | gui.THEME_LIGHT)`).
- The frame's faces: `gui.frame(ui, font, w, h, scale)` takes one font, `gui.frame_fonts(ui, &gui.Fonts { text, text_fallback, mono, mono_fallback }, w, h, scale)` takes the text face with a fallback face beside it (a code point the first face's `cmap` lacks is measured and drawn with the second's glyph, as `gfx.text_fb` does, so CJK and symbols render cleanly) and the monospace face (and its fallback) that an editor's cells are laid out with.
- `gui.widgets` provides a desktop widget suite:
  - Controls: `label`, `label_wrapped` (at a width, or at the width its container gives it when that is 0), `label_selectable`, `button`, `checkbox`, `toggle`, `slider`, `drag_float`, `progress`, `text_input` (horizontal scroll, word jump, undo/redo, IME preedit, Cmd-A/C/X/V clipboard), `text_area` (multiline editing and scroll), `tabs`, `radio`, `segmented`, `dropdown`, `tree_node`, `color_picker` (HSV), `viewport`, `image`, `spacer`, and `separator`.
  - `editor` (`gui.editor`), the document editor an editor or an IDE is built around: see below.
  - [Editable virtual grid](grid.md) provides a caller-owned model with stable row IDs, two-axis virtualization, keyboard navigation, selection, clipboard operations and inline editing. See `examples/datagrid`.
  - Containers and virtualization: `open`, `row`, `col`, `fill_row`, `fill_col`, `pane`, `panel` (titled container), `scroll` (clipped, wheel- and scrollbar-draggable, coasting after a wheel gesture), `split` (draggable divider), and `virtual_begin`/`virtual_end` for virtualized lists of thousands of rows within `NODES_MAX`; each closed by `end` or `end_of`. `spacer` and `flex` are empty space, a fixed amount and what is left.
  - Tables (`gui.table`, see below): `table_begin`, `table_header`, `table_header_end`, `table_body`, `table_row`, `table_cell`, `table_cell_text`.
  - Drag and drop (see below): `drag_item`, `drop_zone`, `make_draggable`, `make_drop_target`.
  - Deferred overlays (drawn after the main tree, hit-tested before it, unclipped by parent panels): `popup_begin`/`popup_end`, `context_menu_begin`, `modal_begin`/`modal_end`, `tooltip`, plus `open_popup`, `close_popup`, and `is_open`.
  - Queries and per-widget overrides: `clicked`, `hovered`, `active`, `focused`, `changed`, `checked`, `value`, `selected`, `color`, `scroll_offset`, `text` (and their `set_*` setters), `wants_mouse` / `wants_keyboard`, `rect` / `clip_rect`, `with_bg`, `with_fg`, `with_border`, `with_radius`, `with_size`, `with_font_size`, `with_disabled`, and frame-level `focus`, `set_focus`, `cursor`, `ime_rect`, `any_changed`, `dropped`, and `boxes`.
- Widgets bound to the program's values (`gui.checkbox_bind(ui, "dark", &mut app.dark)`, `toggle_bind`, `slider_bind`, `drag_float_bind`, `radio_bind`, `tabs_bind`, `segmented_bind`, `dropdown_bind`, `color_picker_bind`, `text_input_bind` and `text_area_bind` into a `[u8; ..N]`): each shows the value it is given and writes back what the user changed, returning whether it did, so the program keeps one copy of its state and needs no `set_*` before the frame and no read-back after it. A change made in pass 2 reaches the variable at the widget's next declaration (the frame after, which `gui.any_changed` owes at once); until then a change of the program's own does not overwrite it, and otherwise what the program holds is what the widget shows, a menu command's or an undo's change included. A colour picker keeps its hue for a grey; `gui.last(ui)` is the id of the widget just declared, for `tooltip` and the other queries.
- A selectable label (`gui.label_selectable(ui, text)`, or `gui.make_selectable(ui, gui.last(ui))` after a `label`, `label_wrapped` or `labelf`) is read-only text the mouse selects: a drag, a double click for a word, a triple click for all of it, Shift-click to move the far end; a click gives it the focus (Tab passes it by), and while it has it Cmd-A selects all and Cmd-C copies. `gui.selection(ui, id)` is what is selected, as byte offsets of its text, and `gui.selected_text(ui, id)` the bytes; the pointer is an I-beam over it. Clicks and the selection follow the characters where they are drawn, a line written right to left and a wrapped label's lines among them (`layout.text_box`, `text_offset_at`, `text_spans`, over `gfx.shape`). Labels, buttons and the other widgets' text are shaped as `gfx.text` shapes them; fields and text areas use the shaped line for hit testing, visual arrow movement and selection spans. Grapheme navigation uses Unicode 17 extended grapheme boundaries (`gfx.grapheme`). Offsets remain UTF-8 byte positions. The monospace document editor moves visually across bidirectional rows and keeps byte offsets and caret affinity. See [large documents and bidirectional editing](large-documents.md).
- `gui.labelf(ui, "clicks {}", n)` is a label of formatted text (`std.fmt`'s format strings, checked at compile time), at most `LABELF_MAX` (256) bytes cut at a character's boundary.
- `gui.interact` is the first half of pass 2, with no GPU: hit-testing overlays before the main tree against the frame's input, hover, press and click, Tab/Shift-Tab focus traversal, Escape dismissal, scrollbar and divider dragging, drag-float scrubbing, a table's sort and column resize, a drag and its drop, text editing, undo/redo, and clipboard handling (`interact_with` accepts custom clipboard callbacks for headless tests; `gui.interact` passes `std.win`'s). It also eases what the widgets are drawn with and coasts the scroll areas (`gui.anim`), and tracks `wants_mouse` / `wants_keyboard`, the pointer shape (`gui.cursor` for `win.set_cursor`), and the IME candidate rectangle (`gui.ime_rect` for `win.set_ime_rect`). `interact_begin` and `interact_end` are its two halves, for a frame that has an editor (which takes its own input step between them).
- `gui.draw` is the second half: the frame's boxes as `lib/gfx` calls under the clip stack. `gui.draw.render(ui, r)` paints the main tree then deferred overlays (`gui.draw.frame(ui, r)` interacts then paints); `render_main` and `render_overlays` split the two layers so callers can draw an embedded GPU viewport or `gui.draw.image` / `image_tinted` underneath popups, dropdowns, tooltips, and modals. It is the only module of `lib/gui` that needs `lib/gfx`'s renderer, so everything else runs with no GPU under `gyr test`.
- A window's frame from start to end is two calls of `gui.draw`: `draw.begin(ui, r, &host, &font)` (or `begin_fonts` with `gui.Fonts`) begins the renderer's frame, clears the target to the theme's background and begins the GUI's at the Host's size and scale, and `await draw.end(ui, r)` arranges, interacts, draws, ends the renderer's frame and presents it, after which the widgets' answers are read. `draw.end_editor(ui, r, id, &mut text, &mut st)` is the same for a frame with an editor (pass 2 in its three steps and the editor's text between the main tree and the overlays), and `draw.finish` / `draw.finish_editor` are the two without presenting, for a program that presents its windows itself. `draw.clear(ui, r)` is the clear alone. A frame that draws a layer of its own between the main tree and the overlays, and a panel inside `lib/game`'s loop (whose `game.begin` and `game.end` begin, end and present the renderer's frame), take the steps themselves.
- The inspector is a debug overlay over the frame: every box outlined in a colour by its depth, the box under the mouse filled with its content box outlined inside its padding, and beside the mouse what `gui.inspect_text(ui, &mut out)` says: how full the frame's tables are (boxes, state entries, label bytes and overlays against their caps), the caps the frame ran into and how unbalanced it is, then the box's kind and label and the containers it is in, its id, its rectangle and content size, how it is sized and padded, its least and most and whether it wraps or is a grid (when it has any), and its state entry. `gui.draw.render_overlays` (and so `render`, `frame`, `end`, `finish`) draws it last while it is on (`gui.set_inspect`, `gui.inspecting`); F12 turns it on and off in a debug build, and `gui.set_inspector_key(ui, Some(key))` names another key (`None`: no key) in any build. `gui.inspected(ui)` is the box it shows. `gui.draw.inspector(ui, r)` draws it on demand.
- `gui.test` drives a frame's widgets from a test by their labels: `test.find(ui, "add")` is the id of the box of that label (a button's or a checkbox's text, a text field's placeholder, a panel's title; a box the mouse can be over before one it cannot), `test.find_kind` the same of one kind, and `test.click(ui, "add")`, `double_click`, `hover`, `wheel(ui, label, dy)`, `drag(ui, source, target)`, `type_into(ui, "name", "Ada")`, `type_text`, `key(ui, Key.Tab)` and `key_with(ui, key, test.cmd())` feed the events a person would and run pass 2a with a clipboard of the module's own (`test.clipboard`, `test.clip_set`), so that `assert(gui.checked(&ui, test.click(&mut ui, "dark")))` is a whole test step. A label no box of the frame has does nothing and gives 0 or false.

#### Desktop components

Run `gyr run examples/workspace` to try the two-pane editor. Choose a row to edit its properties, click a column heading to sort, or drag the Guide tab to another pane. Cmd-R or Ctrl-R resets the selected object.

- After `gfx.open_window`, call `gui.app.init(&mut dev, &w)` to get the UI, host and renderer. Each iteration starts with `await gui.app.begin` and finishes with `await gui.draw.end`. Close the renderer before closing the device and window.
- Use `gui.desktop.style` to derive a reusable appearance from your theme and `apply` to style the last widget. An `inspector` groups `string`, `number` and `flag` bindings. The virtualized `grid` takes row-major strings. Filtering and stable sorting preserve the original row indices returned by `gui.table_selected`.
- Call `gui.desktop.route` after declaring widgets and before interaction. Focused shortcuts take priority over application shortcuts. A modal blocks application shortcuts.
- `gui.dock.Workspace` holds up to 32 tabs across eight caller-arranged panes. Call `dock.begin`, declare each `dock.pane` and close it with `gui.end`, then call `dock.finish` after interaction. For a transfer between windows in the same process, offer a captured drag to `dock.release` before the source consumes its release event. See `examples/windows`.
- `gui.rich.paragraph` lays out colored, sized spans. `gui.rich.markdown` displays headings, bullets, quotes, inline and fenced code, and accent-colored emphasis. It implements a display subset and never fetches resources.
- `gui.accessibility_snapshot` exposes visible semantic controls. The [desktop guide](desktop.md) describes the macOS bridge and remaining limitations.

#### Tables

A table is declared like everything else, in pass 1, and answered after pass 2. What it keeps between frames is an entry of the state table: the column it is sorted by, which way, which row is selected, and one entry a column (the width the program set, and the width this frame's cells are laid out with).

```gyr
let t = gui.table_begin(&mut ui, &style)        // the table and the row its headers go in
gui.table_header(&mut ui, t, 0, "Name")         // click: sort by it (again: the other way)
gui.table_header(&mut ui, t, 1, "Age")          // drag the grip on its right edge: resize
gui.table_header_end(&mut ui)
let body = gui.table_body(&mut ui, t)           // the scrolling body
let (first, last) = gui.virtual_begin(&mut ui, body, rows, row_h, view_h)
for r in first..last {
    gui.table_row(&mut ui, t, r, row_h)         // a click selects it
    gui.table_cell_text(&mut ui, t, 0, name_of(order[r]))
    gui.table_cell_text(&mut ui, t, 1, age_of(order[r]))
    gui.end(&mut ui)
}
gui.virtual_end(&mut ui, rows, last, row_h)
gui.end(&mut ui)                                 // the body
gui.end(&mut ui)                                 // the table
// ... pass 2 ...
if gui.table_sort_changed(&ui, t) {
    let (col, asc) = gui.table_sort(&ui, t)
    if col == 1 { gui.sort_by_f32(&mut order, &ages, asc) } else { gui.sort_by_bytes(&mut order, &names, 10, asc) }
}
```

The library sorts nothing of the caller's: it says which column is sorted and which way (`gui.table_sort`, `TABLE_UNSORTED` when none is; `gui.table_sort_changed` for the frame a header was clicked in), and `gui.sort_by_f32` / `gui.sort_by_bytes` reorder an array of row indices the caller keeps (`gui.table_order` fills it with 0, 1, ... n-1) by keys the caller has for the sorted column — a stable merge sort, so rows of one key keep the order they had. A frame's rows are read through that array. `gui.table_selected` / `gui.table_set_selected` are the selected row (`TABLE_NO_ROW` when none is), and `gui.table_col_width` / `gui.table_set_col_width` a column's width (0 fits its title again, never under `table.MIN_COL_W`). A column is as wide as its title needs until it is resized or given a width; a table that is wider than the space it has is cut by its own clip.

#### Tree view, menu bar, context menus, file dialogs and plots

- **Tree view** (`gui.tree`): `gui.tree_begin(&mut ui, &style)` / `gui.tree_end(&mut ui)` opens a scrollable, focusable tree container (compatible with `gui.virtual_begin` / `virtual_end`). `gui.tree_branch(&mut ui, tv, depth, label) -> (id, open)` declares an indented branch with a disclosure chevron and indent guides, `gui.tree_leaf(&mut ui, tv, depth, label)` a leaf, and `gui.tree_item(&mut ui, tv, depth, is_branch, is_open, label)` a row whose expanded state is owned by the caller. After pass 2, `gui.tree_selected` / `tree_set_selected`, `gui.tree_activated` (double-click or Return) and `gui.tree_toggled` (chevron click, double-click, or Left/Right) report interaction. Keyboard navigation supports Up/Down/Home/End, Right (expand or descend), Left (collapse or jump to parent), and Return/Space.
- **Menu bar and context menus** (`gui.menu`): `gui.menu_bar_begin(&mut ui)` / `gui.menu_bar_end(&mut ui)` declares an in-window horizontal menu bar, with top-level dropdowns via `gui.menu_begin(&mut ui, bar_id, label)` / `gui.menu_end(&mut ui)` (hover-switching while open, `gui.menu_bar_is_open`, `gui.menu_bar_close`). Inside any menu, cascading `gui.submenu_begin(&mut ui, label)` / `gui.submenu_end(&mut ui)`, or `gui.context_menu_begin(&mut ui, id, target_id)` / `gui.context_menu_end(&mut ui)` (which triggers on right-clicking `target_id` or any descendant of it, or programmatically via `gui.context_menu_open` / `context_menu_close`), declare `gui.menu_item(&mut ui, label, shortcut)`, `gui.menu_item_checked(&mut ui, label, shortcut, checked)`, and `gui.menu_separator(&mut ui)`. Shortcuts adapt automatically (`Cmd+` to `Ctrl+` on Ctrl hosts), clicking an enabled item closes the entire menu chain, and Up/Down/Left/Right/Return/Escape navigate menus and submenus by keyboard.
- **File and open dialogs** (`gui.dialog`): cross-platform in-GUI modal dialogs backed by `std.os.dir` and `std.os.path` over a caller-owned bounded `gui.FileDialog` value (`gui.file_dialog_open`, `gui.file_dialog_dir`, `gui.file_dialog_save`, `gui.file_dialog_filter`, `gui.file_dialog_show_hidden`, `gui.file_dialog_show`, `gui.file_dialog_cancel`). Pass 1 declares the modal with `let ids = gui.file_dialog(&mut ui, &mut dlg)` (Up/path bar, substring filter, Hidden toggle, sorted virtualized listing, filename input, Cancel/Open/Save buttons); pass 2 runs `gui.file_dialog_update(&mut ui, &mut dlg, &ids) -> DialogStatus` (`Open`, `Accepted`, `Cancelled`), with `gui.file_dialog_path(&dlg)` holding the chosen path.
- **Charts and plots on `gfx` shapes** (`gui.plot` + `gui.draw`): `gui.plot(&mut ui, &style)` and `gui.sparkline(&mut ui, w, h)` reserve layout boxes in pass 1 and support hover inspection (`gui.plot_view`, `gui.plot_hover` with data coordinates and nearest point). Between `gui.draw.render_main` and `gui.draw.render_overlays`, `gui.draw.plot(&ui, &mut r, id, &series, &opts)` (plus `line_chart`, `bar_chart`, `scatter_plot`, and `sparkline`) renders single- or multi-series Line, Area, Bar (single/grouped, positive/negative), and Scatter plots using `lib/gfx` shapes (`gfx.line`, `gfx.triangle`, `gfx.round_rect`, `gfx.circle`, `gfx.ring`, `gfx.rect`), complete with auto-scaled nice ticks (`plot.nice_step`, `plot.ticks`), grid lines, axes, legend, and an interactive hover crosshair readout.

#### Drag and drop

A box that carries `layout.DRAG` is a drag source and one that carries `layout.DROP` a drop target: `gui.drag_item(ui, text, payload)` is a chip that can be carried, `gui.drop_zone(ui, style)` a container that takes drops, and `gui.make_draggable(ui, id, payload)` / `gui.make_drop_target(ui, id)` mark a box that is already declared (the box under the mouse is the one that is taken, so a card is dragged by the part of it that carries `DRAG`).

A press on a source becomes a drag once the mouse has travelled `anim.DRAG_REACH` (5 points) with the button down; from then on `gui.dragging` is true and `gui.drag_payload` says what is carried, the source is drawn faded and a ghost of it follows the cursor, every drop target is outlined and the one under the mouse (`gui.drop_hovered(ui, id)`) washed in the accent. The button coming up over a target is the drop: `gui.drop_accepted` is true for that one frame, with `gui.drop_payload`, `gui.drop_target` and `gui.drop_source`; over nothing, or after Escape or `gui.cancel_drag`, nothing is dropped. A press that does not travel is still a click, and a press that became a drag is not one. The topmost target under the mouse wins, overlays before the main tree, and an open modal blocks what is under it.

#### Time, animation and scroll inertia

`gui.frame` and `gui.frame_fonts` take the frame's time from the monotonic clock: `gui.dt` is the time since the previous frame (at most a tenth of a second, so a program that was idle does not jump), and `gui.time` the time since the first. `gui.frame_dt` and `gui.frame_fonts_dt` take it instead — what a game with a clock of its own, and a test, uses; a frame of no time lands everything at once.

`gui.anim` is the easing: `step` closes the gap to a target by 1 - e^(-rate*dt) a frame, the same at any frame rate, and `decay` takes a velocity's speed away. Pass 2 uses them for what a frame draws: a control's fill travels between its colours as the hover and a held press ease (`HOVER_RATE`, `PRESS_RATE`), a checkbox's tick fades and a toggle's knob slides as being on eases (`ON_RATE`), a popup, a dropdown's list and a modal fade in as their open state eases (`OPEN_RATE`), a split's divider and a scroll bar do the same. `gui.tween(ui, id, target, rate)` eases a value of the program's own, kept under an id of its choosing.

A scroll area the wheel has fed for `anim.COAST_MIN` (3) frames in a row keeps moving when the wheel stops, losing `anim.FRICTION` of its speed a second until it is under `anim.STILL` pixels a second or reaches an end; one notch of a mouse wheel ends where it lands, and holding the scroll bar stops a coast. `gui.animating` says whether anything was still easing or coasting when the last frame ended: a program that draws only when something changed keeps drawing while it is true (as `examples/widgets` and `studio` do, with `os.runloop.wait_event(4000, false)` for the frames in between).

#### A document editor

Where a `text_area` keeps its own 1024 bytes in the state table, `gui.editor` edits text the caller owns, of any size, and lays it out in monospace cells with `gfx.mono` (the frame's `mono` face and its fallback; a wide code point takes two cells, a tab reaches the next stop), with a gutter of line numbers, the caret's line, the selection, scroll bars and an input method's marked text.

```gyr
var text: [u8; >..<] = []                 // the document: the caller's
var st = gui.editor_state_of(&text)       // what the editor keeps about it
loop {
    gui.frame_fonts(&mut ui, &fonts, w, h, scale)
    let ed = gui.editor(&mut ui, &mut text, &mut st, &gui.editor_opts())
    gui.arrange(&mut ui)
    gui.interact_begin(&mut ui)                          // pass 2a: the frame's widgets
    gui.editor_input(&mut ui, ed, &mut text, &mut st)    // and its editor
    gui.interact_end(&mut ui)
    gui.draw.render_main(&ui, &mut r)
    gui.draw.editor(&ui, &mut r, ed, &text, &st)         // the text, in its box
    gui.draw.render_overlays(&ui, &mut r)
    if gui.changed(&ui, ed) { dirty = true }
}
```

The editor borrows the caller's text for each operation. The text can be a standalone growing array or an owned field such as `doc.text`. Pass `&mut doc.text` when editing and `&doc.text` when drawing. What the editor keeps between frames is a second value the caller owns, `gui.EditorState` (`gui.editor_state()`, `gui.editor_state_of(text)`, `gui.editor_reset(&mut st, text)`): the caret and the selection, the scroll, the line count and the undo log, so a document keeps its place when the widgets around it are rebuilt and two panes may show one document with a caret each. It answers the keys a code editor answers (the arrows; word and line jumps with Option and Command; Page Up and Down; Home and End; Return with the line's indentation; Tab to the next stop, which the editor takes instead of moving the focus, Escape giving the focus up; Backspace and Delete by character, word or line; select all; the clipboard; undo and redo), the mouse (click, drag, double click for a word, triple for a line), the wheel, and an input method's marked text. A menu acts on an editor as its keys do: `gui.editor_cut`, `gui.editor_copy`, `gui.editor_paste` and `gui.editor_select_all` (and `_with` forms that take the program's clipboard), and a right click on an editor focuses it and puts the caret where it is, unless it is in the selection, before a context menu opens there. Undo is a log of the edits themselves in a pool of `EDIT_UNDO_BYTES` (256 KiB) bytes with `EDIT_UNDO_MAX` (1024) records, so text of any size has a history. An edit keeps only the bytes it cut, and an undone edit only the bytes it put in, so typing and pasting take no room in the pool (a paste of any length can be undone); typing and pasting runs coalesce into one step, the oldest edits make room for new ones, and only an edit that cuts more than the whole pool drops the history (never the text). A paste reads the clipboard straight into the text's array, up to `PASTE_MAX` (64 MiB). `gui.editor_copy_state(&mut dst, &src)` copies a state's used parts (a program that keeps one per tab). `gui.editor_lines`, `gui.editor_caret`, `gui.editor_selection` and `gui.editor_reveal` are what it answers.

An editor holds more than one caret. Command-D selects the word at the caret, then each next place the selection's text is found (past the end, from the start again), with a caret of its own; a Command-click adds a caret; an Option-drag selects a column, one caret on each row from the row pressed on to the mouse's; Escape leaves only the editor's own caret (the one Up, Down and the view follow), keeping the focus. Up to `CARETS_MAX` (1024) extra carets take the keys that move and edit, each one in turn from the last in the text to the first. An edit made at every caret is one undo step (an `EditRec` with `join` set goes with the one before it), and a run of keystrokes typed at the same carets coalesces into one step. A copy puts each selection on its own line, and a paste of as many lines as there are carets gives each caret one line. `gui.editor_add_next`, `gui.editor_carets` and `gui.editor_single` are the same for a menu. `EditorOpts.wrap` wraps a line longer than the view onto more rows (after a space where it can, with nothing scrolling sideways), and `EditorOpts.folding` puts a marker by each block in the gutter, which a click folds and unfolds. A block is a line that ends in an opening bracket, up to the line of its closing bracket (found as the bracket match is, within `BRACKET_SCAN_MAX` bytes), or a line with deeper-indented lines after it. Command-Option-[ folds the innermost block at the caret and Command-Option-] unfolds it, as `gui.editor_fold`, `gui.editor_unfold`, `gui.editor_fold_all` and `gui.editor_unfold_all` do. A folded line ends in a `...` marker, and the caret going into its hidden lines, or an edit reaching them, opens it. An editor holds `FOLD_MAX` (256) folds, and an edit before a fold moves it with the text. Both features share one layer: the view scrolls by rows (`editor.Row`: the piece of a line one row shows, walked with `row_next` and `row_prev`), which are the lines when nothing wraps or is folded. `gui.editor_point(ui, id, text, st, at)` gives where a byte offset is drawn (its cell's left edge, its row's top and the row's height), so a program can place a popup or an underline on a wrapped or folded text.

#### The window's side: `gui.Host`

A desktop program that is mostly idle does the same around every frame: wait for an event when nothing changed, feed every event that came, follow the window's size and scale, give the window the pointer shape and the input method rectangle the frame asked for, and stop when it asks to close. `gui.Host` is that state and `gui.wait` the loop:

```gyr
var (w, dev) = match await gfx.open_window("demo", 900, 640) { Ok(p) => p, Err(e) => ... }
var r = match gfx.new(&mut dev) { Ok(r) => r, Err(e) => { gfx.close_window(dev, w); ... } }
var h = gui.host(&w)
while await gui.wait(&mut h, &mut ui, &mut w) {    // false once the window asked to close
    while let Some(e) = gui.event(&mut h) { ... }  // what came, already fed to ui
    draw.begin(&mut ui, &mut r, &h, &font)         // gfx.begin, the clear, gui.frame
    ...
    await draw.end(&mut ui, &mut r)                // arrange, interact, draw, gfx.end, present
}
gfx.close(r)
gfx.close_window(dev, w)
```

`wait` returns at once for the first frame, after a frame whose widgets changed something (`gui.any_changed`) and when the program asked for one (`gui.redraw(&mut h)`: a file loaded, a menu command); while only an animation runs it lets the run loop take events for 4 ms; otherwise it parks in `await w.next()` until an event owes a frame. Every event does but a mouse move that changes nothing the last frame shows: `gui.event_owes(ui, &e)` (called before `e` is fed) is false for a move while the button is up and no drag is under way that leaves the mouse over the same widget, on the same side of a table header's resize grip and as much over the GUI as before (`gui.wants_mouse`), with no tooltip showing (a tooltip follows the mouse). `wait` feeds such a move to the GUI and waits on, so a mouse crossing a window costs a frame where it crosses into another widget and not one for each move; `gui.pump` does not count it as needing a frame. A move that owes nothing right after a move the Host kept takes that one's place among the events `gui.event` gives. `h.quit` is set by `Close` and `Quit`, and a program that asks first (unsaved changes) clears it again. The Host keeps `HOST_EVENTS_MAX` (64) events a frame for `gui.event` (what did not fit is fed to the GUI all the same and counted in `h.dropped`). `gui.pump` is the same with no waiting, for a program of several windows (below); `gui.host_of(w, h, scale)` and `gui.host_feed` (which says whether the event owed a frame) are a Host with no window, for tests.

#### Several windows

`std.win` opens up to `WINDOWS_MAX` (8) windows, and a window's events are its own queue. A program with more than one window gives each its own `gpu.Gpu`, `gfx.Renderer` and `gui.Ui` (a renderer holds a reference to its device, so a struct cannot hold both), and drains them in one loop: `win.poll(&mut w)` takes what a window has without waiting, and `win.wait_event(microseconds)` waits for the next event of any window when there is nothing left to draw (`await w.next()` parks on one window at a time, which is what a program with an executor does). What the windows share is the program's own state: `examples/windows` edits a text in one window and shows it read-only in another, repainting the second when the first changes it (type-checked on every machine, built and linked on a Mac). A `std.win` `Window` is affine: closing one window of a program that keeps the others open means taking it out of the variable that holds it.

Two ways to run it. Event-driven, for desktop apps that are mostly idle: feed every event that came before drawing the next frame (`win.poll` until it is empty: a frame for each event falls behind a moving mouse, and an animation's frames must not keep the events waiting), redraw when something changed, and wait in `await w.next()` for the next one (`examples/widgets` for the compact starter set; `examples/studio` for a full desktop application combining the widget suite, overlays, embedded canvas viewport, light/dark theme switching, and `std.win` native menus, open/save/confirm dialogs, and file drag-and-drop). Inside `lib/game`'s loop, for a debug panel or HUD over the game's frame: `game.begin` takes the window's events, the frame's events are fed to the GUI (`gui.feed` over `game.next_event`, or `gui.feed_game` for Raylib's per-frame sets), and the GUI's draws go through `game.renderer(&mut g)` between the game's own draws and `await game.end` (`examples/hud`).

`gyr test lib/gui/tests` runs its tests natively (layout resolution, a box's least and most, rows that wrap and grids, a wrapped label as tall as its lines, a selectable label's selection and copy, state table and ids, undo/redo, overlays, widgets against fed events, a table's columns, sort, resize and selection and the sorts of the caller's rows, a drag and its drop, the easing of a hover, a press, a toggle and a popup, a program's own tween, and a scroll area's coasting; the editor's own parts — what it keeps, the text it walks, the cells it lays a line out in — and the editor driven against a document the test owns: typing, the caret, the selection and the clipboard, undo and redo, the mouse, the wheel, a read-only editor, a document of 20,000 lines, two panes on one text, several carets (Command-D, an Option-drag, a Command-click, a copy and a paste of a line each), a wrapped line's rows and a folded block's; `end_of` and what the report names, a style's chain and the presets, the inspector's text and key, and `gui.test` itself; none of it needs a window or a GPU). `test/gui/run.sh` holds a debug build's stderr to a golden (`test/gui/debug`: containers left open, an end too many, `end_of` past a container left open, a cap, and a query before pass 2, said once), type-checks seven GUI examples, builds and links `studio`, `windows`, `code`, `charts` and `workspace` on macOS, type-checks the frame benchmark `lib/gui/bench` and runs it for a few frames on a Mac, and holds headless frames to a golden on msl and spirv (their boxes, rectangles, and read-back pixels): one of the widgets and an editor, one of a table and a drag in progress, one of the inspector, a selectable label with its selection's wash, and a docked tree and inspector.

`lib/gui/bench` times a frame: the `studio` example's frame (its Scene, Text, List and Table tabs, and the Scene tab again with the state table full) declared, laid out, answered and drawn by an offscreen renderer with no window, the mouse moving a few pixels before each frame. `cd lib/gui/bench && gyr run . -- FRAMES [CASE]` prints each phase's mean and 90th percentile in microseconds (`declare`, `arrange`, `interact`, `draw`, `flush`, their `total`, and `submit`, the GPU's part, outside the total) and how many of the mouse's moves owed a frame by `gui.event_owes`.

The `dense` case declares 1,500 labels. The `document` case scrolls through 100,000 lines. Run `gyr run lib/game/bench` to measure 32,768 sprites in one batch or 128 batches.

## Hardware abstraction layer (`std/hal/`)

`std/hal/` separates portable traits from target-specific code:

- `std/hal/traits/` defines `I2cBus`, `SpiBus`, `UartTx`, `UartRx`, `Hci`, `Pin` modes, `Pwm`, `Dma`, and `Program`.
- `std/hal/devices/<part>/` holds each microcontroller's `manifest.gyr`, register map (`regs.gyr`), and HAL implementations.
- `std/hal/hosts/<host>/` holds each host platform's `manifest.gyr` and syscall or import definitions.
- `std/hal/linux/` implements `hal.traits` over Linux kernel interfaces (`/dev/gpiochip`, `/dev/i2c-*`, `/dev/spidev`, TTY) so bare-metal drivers run on Linux boards.
- `std/hal/accel/` holds hardware implementations of `Sha256`, `Aes128`, `Rng`, and `Crc32`.
- `std/hal/engines/` holds compile-time lowering passes for `pio`, `cpu`, `msl`, `spirv`, and `cpu_lanes`.
- `std/hal/arch/` holds architecture startup, interrupt glue, and ESP32 blob bindings (`esp_osi`, `esp_ble`, `esp_wifi`).

### I2C masters and the AHT20

`hal.i2c.i2c(sda, scl)` claims both pins and returns an affine master. The compiler checks the pin roles and rejects a second claim on the same controller, even through a different pin pair. The AHT20 borrows the master through `hal.traits.I2cBus`. Gyr statically dispatches each transaction to the concrete bus type.

```gyr
use hal.{i2c, timer, uart}
use drivers.aht20
use fmt

async fn main() -> never {
    var bus = i2c.i2c(GPIO4, GPIO5)
    var sensor = aht20.new(&mut bus)
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    await timer.after(100.ms())
    while (await sensor.init()).is_err() {
        log.warn("AHT20 init failed")
        await timer.after(1.s())
    }
    loop {
        match await sensor.read() {
            Ok(r) => log.info("AHT20 {} C {} %RH", r.celsius, r.humidity),
            Err(_) => log.warn("AHT20 read failed"),
        }
        await timer.after(1.s())
    }
}
```

[The complete example](../test/i2c/climate.gyr) builds for all three RP2 targets. Use unshifted 7-bit addresses. The AHT20 uses `0x38`. For a register read, `await bus.write_read(addr, &command, &mut response)` issues a repeated START between the write and read. Code without an executor can use `sensor.read().block()` or `.block()` on any of the bus methods.

| Target | Bus initialization | How it transfers |
|---|---|---|
| RP2040, RP2350 Arm and Hazard3 | `i2c.i2c(GPIO4, GPIO5)` | I2C0 with FIFO interrupts. GPIO6 and GPIO7 select I2C1. |
| ATtiny85 | `i2c.i2c(PB0, PB2)` | The USI clocks the bus during the first poll. `hal.usi.i2c` still works. |
| ESP32-C3, ESP32-C6 | `i2c.i2c(GPIO4, GPIO5)` | I2C0 completes in the first poll. For interrupts, import `hal.i2c.irq` and use `irq.master(i2c.i2c(GPIO4, GPIO5))`. |
| ESP32-C6 LP core | `lp.i2c(GPIO6, GPIO7)` | Fixed pins. The HAL accepts up to 14 data bytes written and 15 read in one transaction. |
| nRF52840 | `i2c.i2c(P0_04, P0_05)` | TWIM0 interrupts and EasyDMA with a shared 256-byte staging buffer. Each direction may transfer up to `i2c.MAX_BYTES` bytes. |

The masters use standard-mode timing up to 100 kHz. On RP2, GPIO numbers modulo four select SDA0, SCL0, SDA1 and SCL1 in order. The pins may be nonadjacent. [Two tasks can wait on independent controllers](../test/i2c/both.gyr). The compiler rejects two tasks waiting on the same controller. Within one task, overlapping transfers on the same interrupt-driven master return `I2cError.Bus` to the second caller before it can modify the FIFO or DMA buffer. The [RP2 timing setup](../std/hal/i2c/i2c.arm.gyr) follows the [Pico SDK master](https://github.com/raspberrypi/pico-sdk/blob/master/src/rp2_common/hardware_i2c/i2c.c). The [Nordic register definitions](../std/hal/devices/nrf52840/i2c.gyr) use the [nrfx TWIM layout](https://github.com/NordicSemiconductor/nrfx/blob/v3.12.0/mdk/nrf52840.h).

`I2cError.Nack` reports a rejected address or data byte. `Timeout` reports a stalled transfer, `ArbitrationLost` reports another master winning arbitration on RP2 or ESP32, and `Bus` covers other controller errors and unsupported requests. RP2 rejects empty transactions and uses a 25 ms progress timeout. Cancelling an in-flight bus operation resets or disables the controller. The AHT20 polls the busy status for up to 255 reads. It passes through bus errors and reports `Crc` for a bad checksum. A scripted `std.test.MockI2c` can inject `NACK`, `TIMEOUT`, `ARBITRATION_LOST` or `BUS` followed by the device address.

For bulk RP2 transfers, [the DMA example](../test/i2c/dma.gyr) uses `read_dma` and `write_dma`. Both take ownership of a DMA channel and a static buffer and return `(buffer, channel, result)` on success or error. RX uses `dma.buffer` with bytes. TX uses `dma.buffer16` with one byte per halfword, upper bits zero, so the final word can carry STOP. The driver restores the word before returning. A cancelled DMA future aborts the channel and discards both claims, as with `hal.dma`. Ordinary sensor reads need no DMA channel.

#### Measurements and verification

These are whole images in bytes from `build/gyr size --target PART test/i2c/PROGRAM.gyr`. RAM is static allocation. The stack column is the compiler's separate estimate. The portable loggers wait one second between conversions. The [ATtiny85 logger](../test/i2c/avr_async.gyr) uses a 9600 baud software UART on PB1 with the default 1 MHz clock. The separate blocking test `avr` uses `--sim` and checks timeout recovery and both sensor values.

| Target | Program | Flash | Static RAM | Stack |
|---|---|---:|---:|---:|
| RP2040 | climate | 5783 | 128 | 268 |
| RP2350 | climate | 5443 | 128 | 268 |
| RP2350 RISC-V | climate | 5579 | 128 | 240 |
| RP2040 | aht20 (with BMP280 and DMA) | 15871 | 244 | 472 |
| RP2350 | aht20 (with BMP280 and DMA) | 15351 | 248 | 472 |
| RP2350 RISC-V | aht20 (with BMP280 and DMA) | 16243 | 248 | 464 |
| RP2040 | dma | 5824 | 180 | 316 |
| RP2350 | dma | 5448 | 184 | 316 |
| RP2350 RISC-V | dma | 5576 | 184 | 320 |
| ATtiny85 | avr_async | 2654 | 22 | 69 |
| ATtiny85 | avr | 1639 | 0 | 60 |
| ESP32-C3 | esp | 5735 | 124 | 272 |
| ESP32-C6 | esp | 5735 | 124 | 272 |
| nRF52840 | nordic | 4539 | 388 | 240 |

Run `./test/run.sh test/i2c` for the controller and pin tests and `build/gyr test std/drivers/aht20` for scripted failures, CRC and conversion tests. The simulator checks signals on the selected pins, including timing, address and data acknowledgements, repeated starts and STOP. It decodes the logger's two readings at 23.5 °C and 45 %RH, then −10.25 °C and 80 %RH.

To check the packaged firmware, build a UF2 and matching log dictionary for each target, then boot the images in the simulator. The Pico 2 script allows time for the boot ROM on all three targets.

```sh
mkdir -p build/i2c
for part in rp2040 rp2350 rp2350-riscv; do
    image="build/i2c/climate-$part.uf2"
    build/gyr build --target "$part" test/i2c/climate.gyr -o "$image"
    build/gyr sim --target "$part" "$image" --script test/i2c/pico2.run.sim
done
```

#### AHT20 and BMP280 on one bus

The [RP2 board test](../test/i2c/aht20.gyr) reads both sensors on the same pair of pins. Wire SDA to GP4, SCL to GP5, power to 3V3 and ground to GND. Pull both lines up to 3.3 V if the breakout has no pull-ups. Connect GP0 to the RX input of a 3.3 V UART adapter and connect the grounds. The logger uses 115200 baud.

- The AHT20 uses address `0x38`. Call `await sensor.init()` after power-up. Use `await sensor.read()` for a complete measurement or `await sensor.trigger()`, `await timer.after(90.ms())` and `await sensor.finish()` to let the executor sleep during conversion. Both paths check the CRC and distinguish transfer failures from a busy device.
- The [BMP280 example](../std/drivers/bmp280/examples/pressure.gyr) opens address `0x77`. Use `0x76` when SDO is low. `await bmp280.open(&mut bus, addr)` checks the chip ID before writing any configuration and reads 24 bytes of factory calibration. Reuse the returned device for successive forced conversions. Call `await dev.trigger()`, wait 12 ms and call `await dev.finish()` for temperature in °C and pressure in Pa. `Error.Transfer(e)` carries the original bus error. A different chip gives `WrongId(id)`, an unfinished conversion gives `Busy` and invalid calibration or data gives `Invalid`. Compensation follows the [Bosch BMP280 data sheet](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmp280-ds001.pdf).

The ATtiny85 runs the AHT20 application. The BMP280 compensation tests also fit, but a blocking program that opened the BMP280 over USI, triggered one conversion and checked both results needed 9922 bytes of flash. The ATtiny85 has 8192 bytes.

For a shared bus, the board test scopes each mutable borrow to a single sample. It tries both pressure sensor addresses each time. This exercises recovery after a NACK and lets either device keep working if the other is absent. The first AHT20 measurement checks DMA transmit, receive and CRC. Later readings use FIFO interrupts. On RP2350 Arm, a watchdog returns a stalled startup to BOOTSEL after eight seconds. It disarms after the third pass.

The [physical RP2350 Arm capture](../test/hw/rp2350/aht20.board.log) contains 26 consecutive pairs at a mean interval of 1.0082 s, with zero dropped UART bytes. The AHT20 reported 22.293–22.352 °C and 50.324–51.191 %RH. The BMP280 at `0x77` returned ID `0x58`, 22.582–22.762 °C and 97832–97897 Pa. This checks communication and decoding. Absolute accuracy requires a calibrated reference.

The simulator accepts `bmp280 0x76` or `bmp280 0x77` and `expect bmp280 ADDR reads N`. Its forced-mode model uses Bosch’s fixed reference calibration and ADC sample (25.082 °C and 100653 Pa). A full six-byte read counts once per conversion. The AHT20 model accepts changing temperature and humidity. Run the combined simulation and the recorded hardware check with

```sh
build/gyr sim --target rp2350 test/i2c/aht20.gyr --script test/i2c/bmp280.run.sim
sh test/hw/check_climate.sh test/hw/rp2350/aht20.board.log
```

To collect a fresh log, put the RP2350 into BOOTSEL and set `PORT` to the UART adapter. The load replaces the program on the board. Start the monitor in one terminal and run `picotool reboot` from another after the monitor opens. Capture at least ten pairs.

```sh
mkdir -p build/i2c
build/gyr build --target rp2350 test/i2c/aht20.gyr -o build/i2c/aht20-rp2350.uf2
picotool load -v build/i2c/aht20-rp2350.uf2
build/gyr flash --monitor build/i2c/aht20-rp2350.fmt --port "$PORT" --until 30s >build/i2c/board.log
sh test/hw/check_climate.sh build/i2c/board.log
```

## Built-in drivers (`std/drivers/`)

Each driver under `std/drivers/` is a self-contained package with its own `gyr.toml`, `src/`, `tests/`, and `examples/`.

| Driver | Tier | Requires | What it drives | Budgeted examples |
|---|---|---|---|---|
| `aht20` | 0 | `hal.I2cBus` | AHT20 temperature and humidity sensor | ATtiny85 (`600 B`), RP2040, RP2350, ESP32-C3/C6, nRF52840, Linux |
| `bmp280` | 0 | `hal.I2cBus` | BMP280 pressure and temperature sensor | RP2040 and RP2350 (`3600 B` each), RP2350 hardware |
| `ws2812` | 0 | `programs \| exact-timing` | WS2812 LED strips via PIO on RP2 parts or CPU engine on AVR | ATmega328P (`750 B`), RP2040 (`200 B`), RP2350 (`200 B`) |
| `ble` | 0 | `hal.Hci` | BLE advertiser over HCI (runs over ESP32-C3 VHCI blob or mock controller) | ESP32-C3 BLE beacon |

Run `gyr size --driver aht20` or `gyr size --driver ws2812` to verify a driver's byte count against its `[size]` budget.

## Testing helpers (`std.test`)

`std.test` provides mock transports for deterministic testing under `gyr test`:

- `std.test.pipe` provides in-memory async byte pipes.
- `std.test.fault.reader(&mut src, after, error)` and `fault.writer(&mut dst, after, error)` wrap a stream source or sink. After the specified number of bytes, nonempty operations fail with the chosen stream error. A read stops at the boundary and fails on the next call. A write crossing it delivers the prefix and fails in that same call.
- `std.test.loopback` provides a loopback network interface.
- `std.test.net` provides a mock packet device.
