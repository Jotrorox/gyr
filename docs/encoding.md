# std.encoding — JSON and TOML read and written, and the numbers of text formats

This file is the spec of `std/encoding/`: `encoding.num` (§3), the
numbers both formats share; `encoding.json` with `encoding.json.scan` and
`encoding.json.write` (§4, §5); `encoding.toml` with
`encoding.toml.write` (§6); of `tools/pow5_tables.c`, and of the tests
and the benchmark under `test/encoding/` and `bench/encoding/` (§7, §8).
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

## 1. What it is for

Configuration read at start-up (a TOML file next to a host program, a
JSON blob a board receives), and messages exchanged with the outside
world (JSON over HTTP, std.http's bodies). The same modules serve a
Cortex-M part and a host: nothing allocates, nothing recurses, every
table has a limit, and a program pays only for what it reaches.

```
use encoding.json

var nodes: [json.Node; 64] = [json.NODE; 64]
let root = json.parse(&text, &mut nodes)?
let port = root.get("server").get("port").as_u32().unwrap_or(8080)
var it = root.get("users").iter()
while let Some(u) = it.next() { … u.get("id").as_u64() … }

var out: [u8; 256] = [0; 256]
var w = json.writer(&mut out)
w.begin_object().key("port").uint(port).end()
let n = w.finish()?
```

## 2. The shape shared by both formats

**A tape of the caller's nodes.** `parse(text, &mut nodes)` reads the whole
text in one pass and describes every value in a `Node` of the caller's
array: no heap, and a document too large for the array is the error
`Full` at the byte where the nodes ran out, never a trap. A node is 16
bytes in JSON (§4.2) and 40 in TOML (§6.2); a document's size in nodes is
its count of values (TOML: of values and tables). The array can be a local
of a task, a `static var`, or anything else of the program's choosing.

**Views, not copies.** A scalar is the span of the text it was read from.
Strings without escapes are returned as views of the text (`as_str`);
those with escapes are decoded only when asked, into a buffer the caller
gives (`text(&mut buf)`) or compared without one (`eq`). Numbers are
checked by the grammar when parsed and converted when asked (`as_i64`,
`as_u32`, `as_f64`…). So the text must outlive the values and stay in
RAM: a struct field may hold only a RAM reference (docs/ir.md §1), and
a `Value` holds the text. Text in flash (a string literal, a file read at
comptime) is copied into an array first.

**Values by value.** A `Value` is the text, the node array and an index
(five words on a 32-bit part, three on a host). Lookups take and return
values; a lookup that finds nothing returns the *missing* value, on which
every lookup again returns the missing value and every conversion
`None`. A path is therefore written as one chain and tested once, at its
end (`root.get("a").get("b").at(2).as_u32()`), and `unwrap_or` gives the
default. `exists()` tells the missing value from a found one (a JSON
`null` is found).

**Methods.** Every function whose first parameter is a `Value`, an `Iter`
or a `Writer` is called as a method (`v.get(k)`), the way std.str's
`Split` is. The writers live in their own modules (`encoding.json.write`,
`encoding.toml.write`) because their methods share names with the values'
(`key`, `raw`); `json.writer(&mut buf)` and `toml.writer(&mut buf)` make
them, so a program imports only `encoding.json` or `encoding.toml`.

**Errors.** A refused text gives `Err(Error { fault, at })`: the first
rule broken and the index of its byte; `describe(fault)` is a phrase for a
message and `line_col(text, at)` the line and column (from 1). The
parser stops at the first fault.

**Writers.** A writer fills a byte buffer; past its end the text is
counted, not written, and `finish()` is `Err(Full { needed })` with the
whole length, as `fmt.write` is (docs/fmt.md §9). Every method returns the
writer so calls chain. `finish()` closes what is still open. The writers
keep one bit per open container and no keys: a key outside an object, a
value without its key, or a TOML key written twice is text the format
refuses, and is the caller's to avoid.

## 3. `encoding.num`

| item | what |
|---|---|
| `parse_u64(s) -> Option<u64>` | decimal digits (underscores skipped), None past 2^64 - 1 |
| `parse_i64(s) -> Option<i64>` | an optional sign, then as parse_u64, None outside i64 |
| `parse_radix(s, base) -> Option<u64>` | digits of base 2, 8 or 16 without prefix |
| `f64_bits(s) -> Option<u64>` | the binary64 nearest the decimal s, ties to even (§3.2) |
| `to_f64(s) -> Option<f64>` | the same as an f64 (a host: CAPS.fpu64) |
| `from_bits(b) -> f64`, `to_bits(v) -> u64` | the f64 and its bits (§3.4) |
| `format_f64_bits(b, out) -> usize` | the shortest text that reads back as b (fmt.ryu) |

The texts are ones a caller has checked against its own grammar (JSON's
or TOML's number): an optional sign, digits, an optional fraction and
exponent; an underscore anywhere is skipped; any other byte is None.

### 3.1 Integers

Overflow is refused, never wrapped: `parse_u64` compares against
1844674407370955161 and the last digit before each step; `parse_i64`
takes the magnitude and allows 2^63 only with a minus sign.

### 3.2 Decimal to binary64: Eisel-Lemire

The decimal is scanned once (`scan`): its first 19 significant digits
into a u64 `w` (leading zeros skipped, a leading zero of the fraction
counted against the exponent), the power of ten `q` they are scaled by,
and whether a nonzero digit was cut after the 19th. Zero is ±0 at once.
Then fast_float's `compute_float` for binary64 (Daniel Lemire, "Number
Parsing at a Gigabyte per Second", Software: Practice and Experience
2021), in integer arithmetic:

1. q below -342 is zero, above 308 an infinity;
2. w is normalised (shifted left by its leading zeros) and multiplied by
   the 128-bit approximation of 5^q from `tables.gyr`; a second product
   with the low word is made only when the high word's low nine bits are
   all ones (the truncation could carry). Noble Mushtak and Daniel Lemire
   ("Fast Number Parsing Without Fallback", 2023) prove that for an exact
   w no further fallback is needed;
3. the binary exponent is `((217706 * q) >> 16) + 63 + upper - lz + 1023`;
   a subnormal is shifted and rounded there; otherwise the 54-bit
   mantissa is rounded half up, except at an exact halfway point (product
   low word ≤ 1, q in [-4, 23], the mantissa's last two bits 01) where it
   rounds to even; a carry out bumps the exponent; 0x7FF is an infinity.

A 64 × 64 → 128 product is four 32-bit products (`mul128`, as fmt.ryu
has), so the whole path runs on every part.

**Cut digits.** When digits were cut, `w` and `w + 1` bracket the true
value; both are converted, and if they give the same bits that is the
answer (fast_float's rule). Only when they differ does the exact path
decide (§3.3).

**The table.** `tools/pow5_tables.c` writes `std/encoding/num/tables.gyr`
(`build/pow5_tables > std/encoding/num/tables.gyr`): row q - Q_MIN for q
from -342 to 308, high word then low word, top bit set; for q ≥ 0, 5^q
truncated to 128 bits; for -27 ≤ q < 0, floor(2^(z + 127) / 5^-q) + 1
with z the bit length of 5^-q; below, floor(2^(2z + 128) / 5^-q) + 1
truncated to its top 128 bits — fast_float's `table_generation.py`, made
with a libc-only bignum as `tools/ryu_tables.c` makes fmt.ryu's. 10.4 KB
of flash, reached only by a program that converts a float.

### 3.3 The exact path (`slow.gyr`)

Go's `strconv` decimal (after Ken Thompson): the digits, up to 800, with
the decimal point's place; shifted right or left by powers of two (at
most 28 bits a step) until the value is in [1/2, 1), then by 53 bits,
read off as an integer and rounded half to even, with a nonzero digit
beyond the 800 kept counting as above halfway. The left shift here is a
carry pass from the last digit with the carry's digits put in front,
instead of Go's table of leading digits. It is reached only by a text of
more than 19 significant digits whose two neighbours round apart (the
exact midpoints of `test/encoding/tests/floats.txt` are such texts), and
costs a few microseconds and 800 bytes of stack.

### 3.4 The f64 and its bits

`f64` exists only on a target whose capabilities say fpu64 (the hosts,
docs/simd.md §10), and code that is not reached costs nothing, so the
modules declare their f64 functions everywhere. On a host
(`float.host.gyr`) a bit pattern and its value are the same eight bytes,
read through `hal.host.view_as`; elsewhere (`float.gyr`) the value is the
significand scaled by exact powers of two and the bits are fmt.float's
arithmetic.

## 4. `encoding.json`

RFC 8259, strictly by default.

| item | what |
|---|---|
| `parse(text, nodes) -> Result<Value, Error>` | the document; strict RFC 8259 |
| `parse_with(text, nodes, opt) -> Result<Value, Error>` | with `Options { comments, trailing_commas }`; `STRICT`, `RELAXED` (§4.5) |
| `Node`, `NODE` | a tape entry, and the value to fill an array with |
| `Kind { Missing, Null, Bool, Number, String, Array, Object }`, `v.kind()` | what a value is |
| `v.exists()`, `is_null`, `is_bool`, `is_number`, `is_string`, `is_array`, `is_object` | tests |
| `v.get(key)`, `v.has(key)`, `v.at(i)`, `v.len()` | a member (the first of a repeated name), an element, the count |
| `v.path("a.0.b")` | members and indexes separated by dots |
| `v.pointer("/a/0/b")` | RFC 6901 (`~0`, `~1`) |
| `v.key()` | the key of an object member's value |
| `v.as_bool()`, `as_i64`, `as_u64`, `as_i32`, `as_u32`, `as_u16`, `as_u8` | an integer (no fraction or exponent) that fits |
| `v.as_f64()`, `as_f64_bits()`, `number_text()` | any number, nearest; the bits; the text |
| `v.as_str()` | a string without escapes, as a view |
| `v.text(&mut buf)`, `v.text_len()`, `v.eq(s)` | a string's value, its length, a comparison |
| `unescape(text, out) -> Option<usize>` | a checked string's text decoded |
| `v.raw()` | the value's text as the document has it |
| `v.iter()` → `Iter`, `it.next() -> Option<Value>`; `v.each() { x => … }` | elements, or members' values |
| `writer(buf)`, `pretty(buf, indent)` | a writer (§5) |
| `Error { fault, at }`, `Fault`, `describe`, `line_col` | §2 |
| `DEPTH_MAX` | 64 |

### 4.1 The parser

A loop over three states with an explicit stack of the open containers
(DEPTH_MAX deep): a value is expected, a key is expected, or a value has
ended. A value appends its node; an opening bracket appends its node and
pushes it, and a closing one writes, into the container's node, the
index past its last descendant and pops it. After each element the
container's count grows. Blanks are space, tab, CR and LF. Literals are
matched whole; a number is checked by RFC 8259's grammar (a lone `0`
before more digits, `1.`, `.5`, `+1`, `1e` are refused) and marked
integer when it has neither fraction nor exponent; a string is checked
while it is found (§4.3). After the value only blanks may follow
(`Trailing`).

### 4.2 The tape

```
struct Node { kind: u8, flags: u8, start: u32, len: u32, end: u32 }
```

A scalar's `start` and `len` are its text (a string's without the
quotes); a container's `start` is its bracket and `len` its count of
elements (an object: members). `end` is the index of the node after the
subtree: so `get` walks an object's members by jumping from each value to
the next key over whole subtrees, and `at(i)` does the same over i
elements. An object's member is two nodes, its key (a string) and its
value; the value's flags say it is a member's (`key()` is the node before
it). Flags: the string has an escape, the number is an integer, the bool
is true, the value is a member's. `raw()` of a container finds its closing
bracket by going down the chain of last children to a scalar or an empty
container and then skipping, from the end of its text, one bracket per
container of the chain over blanks, commas and comments.

### 4.3 Strings and the scan

A string is checked as it is found: each escape is one of `\" \\ \/ \b \f
\n \r \t` or `\u` with four hex digits (otherwise `Escape`), a byte below
0x20 is `Control`, and a byte of 0x80 or more starts a UTF-8 sequence
that `str.utf8.decode` must take (no overlong form, no surrogate, nothing
above U+10FFFF; otherwise `Utf8`). A lone surrogate written as `\uD800`
is taken (the grammar allows it) and decoded as U+FFFD.

The bytes between those that need a look are skipped by
`encoding.json.scan.plain_run(s, i)`: the index of the first quote,
backslash, control byte or byte ≥ 0x80. On a host (`scan.host.gyr`) it
reads eight bytes a word, as std.str's `find` does (docs/stacks.md §8.2):
of a word x, bit 7 of each byte of

```
((q - 0x01…01) & ~q) | ((b - 0x01…01) & ~b) | ((x - 0x20…20) & ~x) | x
```

with q = x ^ 0x22…22 and b = x ^ 0x5C…5C, flags a quote, a backslash, a
byte below 0x20 and a byte of 0x80 or more; a borrow flags spuriously only
above a byte truly flagged, so the lowest flag is the answer; the last
word overlaps the one before it. The writers use the same scan for the
runs they copy unescaped.

Decoding (`text`, `unescape`, `eq`) turns each escape into its byte or
its UTF-8 sequence, a high surrogate followed by a low one into one
scalar value, and any other surrogate into U+FFFD.

### 4.4 Lookups

`get` compares a key's text with the name; a key with an escape is
compared through its decoded bytes, without a buffer. A repeated name
(RFC 8259 says names should be unique) finds its first member. `path`
splits at dots: in an array the segment must be decimal digits; `pointer`
follows RFC 6901 and decodes `~1` and `~0` into a 256-byte segment
(longer is missing).

### 4.5 Options

`parse_with(text, nodes, json.RELAXED)` takes comments (`// …` to the end
of the line, `/* … */`) wherever blanks may be, and a comma before a
closing bracket: what editors call JSONC, for configuration files. A
`[,]` or `{,}` is still refused.

### 4.6 Limits

DEPTH_MAX open containers (`Depth`), the node array (`Full`), texts under
4 GB (`Size`: node offsets are u32).

## 5. `encoding.json.write`

| method | writes |
|---|---|
| `begin_object()`, `begin_array()`, `end()` | brackets; `end` closes the innermost |
| `key(k)` | `"k":` (escaped), before a member's value |
| `str(s)` | a string, escaped: `"` `\` and control bytes, the short forms where JSON has them, else `\u00XX`; other bytes as they are |
| `uint(v)`, `int(v)` | a u64, an i64 |
| `float(v)`, `float_bits(b)` | the shortest text that reads back (fmt.ryu: `0.1`, `100.0`, `1e21`); NaN and the infinities as `null` |
| `boolean(v)`, `null()` | literals |
| `raw(t)` | text that already is JSON (a parsed value's `raw()`) |
| `finish() -> Result<usize, Full>`, `written()` | §2 |

`json.pretty(&mut buf, indent)` puts each element on its own line,
`indent` spaces a level, a space after each colon, and empty containers
as `[]` and `{}`. Commas are the writer's: a bit per open container (64
levels) says whether it has an element.

## 6. `encoding.toml`

TOML 1.0.0.

| item | what |
|---|---|
| `parse(text, nodes) -> Result<Value, Error>` | the root table |
| `Node`, `NODE` | a tree entry, and the value to fill an array with |
| `Kind { Missing, String, Integer, Float, Bool, Datetime, Array, Table }`, `v.kind()` | |
| `v.exists()`, `is_table`, `is_array`, `is_string`, `is_integer`, `is_float`, `is_bool`, `is_datetime` | |
| `v.get(key)`, `v.has(key)`, `v.at(i)`, `v.len()`, `v.path("a.b.0.c")` | one key (unquoted, may hold dots); an element (an array of tables' tables too); a dotted path |
| `v.key()`, `v.key_text(&mut buf)` | the key as written, and decoded |
| `v.as_bool()`, `as_i64`, `as_u64`, `as_i32`, `as_u32`, `as_u16`, `as_u8` | integers of any base that fit |
| `v.as_f64()`, `as_f64_bits()` | a float (`inf`, `nan` too), or an integer converted |
| `v.as_datetime() -> Option<write.Datetime>` | §6.3 |
| `v.as_str()`, `v.text(&mut buf)`, `v.text_len()`, `v.eq(s)` | strings, as in JSON |
| `v.scalar_text()` | a number's, bool's or datetime's text |
| `v.iter()`, `it.next()`, `v.each() { x => … }` | a table's values (each with its `key()`) or an array's elements, in document order |
| `writer(buf)`, `date(y, m, d)`, `time(h, m, s, ns)`, `datetime(date, time, offset_minutes)` | §6.4 |
| `datetime_of(t) -> Option<write.Datetime>` | a datetime's text read |
| `DEPTH_MAX`, `KEY_PARTS_MAX` | 64 nested arrays and inline tables; 32 parts of a key |

### 6.1 The tree

```
struct Node { kind, flags, sub: u8, key, klen, val, vlen, first, last, next, count: u32 }
```

TOML lets a table grow in pieces (`[a.b]` after `[c]`, a dotted key after
a header), so its nodes are a tree of linked children rather than a tape
in document order: each container has its first and last child and its
count, each node its next sibling; node 0 is the root table. `key/klen`
is a node's key text without quotes (none for an array's element),
`val/vlen` a scalar's text (a string's between its delimiters, a
multi-line string's without the newline right after the opening one).
`sub` is a string's kind (basic, literal, and their multi-line forms) or
an integer's base. Flags: the key has an escape; the string's value is
not its text (an escape, or a multi-line string's line-ending
backslash); a table its own header defined; a table a dotted key
defined; an inline table or array value (closed); an array of tables;
the bool true. A table's keys are found by walking its children, so a
table of k keys costs O(k²) to build: right for configuration, slow for
a table of tens of thousands of keys.

### 6.2 The rules

The document is read a line at a time: blanks, a comment, a header or a
`key = value` pair, then the end of the line (`Newline`). Keys are bare
(`A-Za-z0-9_-`), basic strings (escapes) or literal strings, dotted with
blanks allowed around the dots. While reading, every rule of the
specification is checked:

- a key is defined once (`Duplicate`), compared by its value (`"a"`,
  `'a'` and `a` are one key);
- a header's inner parts go into existing tables (an array of tables:
  its last table), tables a dotted key made included, or make implicit
  ones; its last part may name an implicit table, which it then defines,
  but not a table a header or a dotted key already defined, an inline
  table, or a value (`Table`);
- `[[name]]` appends a table to an array of tables, and refuses anything
  else of that name (`Table`);
- a dotted key's inner parts go into or make tables, but not into a table
  a header defined, an inline table, an array or a value (`Table`), so
  that `[fruit] apple.color = …` followed by `[fruit.apple]` is refused
  and `[fruit.apple.texture]` taken, as the specification's example says;
- an inline table and an array value are closed to later keys and
  headers: only their own pairs (dotted ones included) go in.

Values: strings of the four kinds (basic escapes `\b \t \n \f \r \" \\
\uXXXX \UXXXXXXXX`, a scalar value; no control byte but tab, newlines
only in the multi-line kinds; a multi-line basic string's line-ending
backslash trims the blanks and newlines after it; up to two quotes before
the closing delimiter belong to the string; UTF-8 checked); integers in
decimal (an optional sign, no leading zero) or with `0x`, `0o`, `0b` (no
sign), underscores only between digits, within i64 (`Number`); floats
with a fraction, an exponent or both, `inf` and `nan` with an optional
sign; `true` and `false`; datetimes (§6.3); arrays over lines with
comments and a trailing comma; inline tables on one line, without a
trailing comma. Arrays and inline tables nest through an explicit stack,
DEPTH_MAX deep. A byte order mark at the start is skipped; CRLF ends
lines as LF does.

### 6.3 Datetimes

`write.Datetime { year, month, day, hour, minute, second, nanosecond,
offset_minutes, has_date, has_time, has_offset }` (in the writer's module,
which `encoding.toml` uses, so that both can name it). RFC 3339 as TOML
takes it: `T`, `t` or a space between date and time, `Z`/`z` or
`±HH:MM`, a fraction of any length (nanoseconds kept, more digits
dropped), the local forms without offset, date or time. The calendar is
checked (days of the month with leap years; hour ≤ 23, minute ≤ 59,
second ≤ 60 for a leap second).

### 6.4 `encoding.toml.write`

| method | writes |
|---|---|
| `table(path)`, `array_table(path)` | a blank line, then `[path]` or `[[path]]`, each dotted segment bare or quoted |
| `key(k)` | `k = ` (quoted when not bare); in an inline table `, ` between pairs |
| `str(s)`, `int(v)`, `float(v)`, `float_bits(b)`, `boolean(v)`, `datetime(d)`, `raw(t)` | values; floats as fmt.ryu's shortest text, the infinities and NaN as `inf`, `-inf`, `nan` |
| `begin_array()`, `begin_inline()`, `end()` | `[a, b]`, `{ k = v }` on one line |
| `finish()`, `written()` | §2 |

A top-level pair's line ends when its value is complete.

## 7. Tests

- `std/encoding/num/tests/` (9 tests): integers at their limits, radix,
  decimals to bits (hand-worked and strtod's), subnormals and the limits,
  ties to even, texts that take the exact path, refusals, ryu's text
  reading back.
- `std/encoding/json/tests/` (18): a configuration end to end; RFC 8259's
  grammar taken and refused, each fault at its byte (in the manner of
  Nicolas Seriot's JSONTestSuite); depth and tape limits; line and column;
  the relaxed options; escapes, surrogates and decoding; every kind and
  conversion; `raw()`; iteration and keys; RFC 6901 escapes; the writers,
  compact, pretty, full and unclosed, round trips; and 400 mutated
  documents (bytes flipped, replaced by structural ones, removed, the text
  cut short; strict and relaxed), each walked when it parses: nothing
  traps.
- `std/encoding/toml/tests/` (16): the specification's examples for keys,
  strings, numbers, datetimes, tables, arrays of tables and inline
  tables; its invalid cases with their faults (in the manner of
  toml-test); limits and positions; the writer, and documents written
  and read back; 400 mutated documents, as JSON's.
- These run in the simulator on the RP2040 with `gyr test std` (and on
  the RP2350 with the suite's `--target rp2350`), and natively through
  `test/encoding/run.sh`, which also runs `test/encoding/tests/`:
  `floats.gyr` checks `f64_bits` and `to_f64` against `floats.txt`, 10 000
  decimals with the bits this libc's strtod gives them (made by
  `test/encoding/floats.c` from a fixed seed: random doubles at 17 digits
  and at their shortest, random digit strings of 1-19 and 20-40 digits
  with exponents across the range, the exact midpoints between
  neighbouring doubles and a digit either side of them, subnormals,
  integers around 2^53 and 2^64, JSON-style fractions); `host.gyr` checks
  `as_f64` and the writers' `float` of both formats and that 2 000 floats
  written as JSON read back as the same bits. The script then makes the
  table again with this libc and compares the bytes.

## 8. Throughput

`sh bench/encoding/run.sh build/gyr .` builds `bench/encoding/json.gyr`
and `toml.gyr` for this machine (`opt = "speed"`), runs each `RUNS` times
(default 5) and writes the best into this machine's section of
`bench/encoding/results.md` (`UPDATE=1`): MB/s of a whole parse — every
byte checked, the tape or tree built — and a lookup per record. JSON's
input is the tokeniser gate's generated text (bench/host/speed/json.gyr,
docs/host.md §20); TOML's, generated arrays of tables with every scalar
kind.

## 9. Not there

- **Typed decoding into structs.** Gyr has no reflection over a struct's
  fields at compile time (docs/comptime.md §7), so there is no
  `decode<T>`; the values are read by lookups. `std.bytes`' `from_bytes`
  is the compiler's own, for wire layouts.
- **Text in flash.** A `Value` holds the text in a struct field, which is
  a RAM reference (§2).
- **Streaming input.** The whole text is in memory; a document arriving
  in pieces is gathered first (std.http's body, a file).
- **TOML 1.1** (`\e`, `\xHH`, newlines in inline tables) and JSON5.
