# std.fmt — deferred logging, the soft UART under it, the log table, and the buffer formatter

§9 is the spec of the Tier 1 buffer formatter (Phase 3 task 63):
`std/fmt/write.gyr`, format calls in the type checker (`format_call` in
`src/check.c`, `fmt_piece` in `src/fmt.c`) and the capability rule that
keeps it out of a Tier 0 build (`src/manifest.c`). §10 is the spec of the
decoder written in Gyr (Phase 4 task 78: `std/fmt/decode/`, the bridge
under `GYR_DECODER` in `src/fmt.c`, the table as bytes) and of
`meson.build`'s bootstrap that links it into gyr; §11 of floats (`fmt.ryu`,
`std/fmt/float/`, `tools/ryu_tables.c`) and of `fmt.sink`, format calls
into any sink, stdout among them. The rest of this file
is the spec of Phase 1's deferred logging (task 20): the
modules `std/fmt/fmt.gyr` (`use fmt`) and `std/hal/uart/uart.gyr` (`use
hal.uart`), the trait `hal.traits.UartTx`, what the type checker does
with a log call (`src/check.c`, `log_call`), the log table and its text
form, and the one decoder `gyr sim` and `gyr flash --monitor` share
(`src/fmt.c`, `src/fmt.h`). The soft UART's transmitter is the backend's
(docs/avr.md §6.9); the monitor and the port are docs/flash.md. The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

doc.pdf: "Logging / defmt-style deferred formatting — Tier 0 — Format
strings stay on the host; the device sends a 2-byte ID + args, ~60 bytes
of flash"; the std tree's "fmt/ deferred logging, IDs + args (0)"; the
example's `_ = timer.after(1.h()) => log.info("alive")`; "Hardware buses
via traits: SpiBus, I2cBus, UartTx / UartRx"; and the tier table's soft
UART ("bit-banged buses … a few bytes of state; cycle-exact timing from
gyr timing"). The plan (task 20): "`--monitor` then reopens the port at
the baud the program's soft UART declares, reads raw bytes, and decodes
the deferred-log stream: a 2-byte ID looked up in the table the compiler
wrote beside the .hex, followed by the arguments in wire layout, printed
with the format string from the table and a host timestamp."

## 1. A program that logs

```
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    let count: u16 = 1234
    log.info("hello")
    log.warn("count = {} ({:x}), ok {}", count, count, count > 1000)
    loop {}
}
```

The logger is a value (`fmt.Log<T>`) holding its byte sink, any type
that implements `hal.traits.UartTx`; on the ATtiny85 that is the soft
UART. `log.info(…)` is doc.pdf's call. The device sends, per call, the
call's ID and its arguments; `gyr build` writes the table that gives
them meaning beside the image (`PROG.fmt`), and the simulator and the
monitor print

```
0.002195 warn  count = 1234 (4d2), ok true
```

## 2. `hal.traits.UartTx` and `hal.uart`

```
pub trait UartTx {
    async fn write(&mut self, b: u8)
}
```

doc.pdf: "One trait, no blocking twin. trait UartRx { async fn read(&mut
self) -> u8 } is the only signature; a Tier 0 implementation completes
immediately or waits on a flag … Code without an executor, and tests,
call rx.read().block(), which spins on the spot and is reported by gyr
size." So `write` is async: a task writes `await tx.write(b)`, plain code
`tx.write(b).block()`. The soft UART's `write` completes immediately: it
never suspends, so async lowering makes both the plain call of the
transmitter (docs/async.md §10): the async signature costs nothing, and
`gyr size --traps` still lists each `.block()`.

`hal.uart` (the ATtiny85 has no UART; the tier table makes it a soft one):

| item | what |
|---|---|
| `affine struct SoftTx<baud: u32> { mask: u8 }` | a pin of port B claimed for sending; the baud is a value argument of the type, so it is a constant wherever a byte is sent (docs/bytes.md §6.2) |
| `#[claim(p)] soft_tx<baud: u32>(p: Pin) -> SoftTx<baud>` | claims `p` (docs/manifest.md §7), drives it high (the idle line) and makes it an output; `uart.soft_tx(PB2, baud = 9600)` |
| `async write<baud: u32>(t: &mut SoftTx<baud>, b: u8)` | sends `b`: 8N1, least significant bit first, ten bit times (`UartTx`'s method); it never suspends |
| `#[intrinsic] uart_tx(mask: u8, b: u8, baud: u32)` | the backend's transmitter (docs/ir.md §4, docs/avr.md §6.9) |

A bit is `round(clock / baud)` cycles of the configured clock
(docs/manifest.md §13), exact from edge to edge, with interrupts held off
for each byte. The manifest pass checks it at each `soft_tx` call,
against the clock: fewer than the transmitter's 9 cycles, or more than
2 % off the baud, is an error at the call (`the soft UART cannot send
115200 baud on the attiny85 at 1000000 Hz: the nearest bit time, 9
cycles, is 3.6 % off (at most 2 %)`; the backend checks again at each
`uart_tx`). 9600 baud at the factory 1 MHz is 104 cycles (0.16 % slow);
115200 baud at the Digispark's 16.5 MHz is 143 (0.16 % fast). A
transmitter is not closed: its pin stays claimed.

**On a Cortex-M part** `hal.uart` is UART0's PL011 (docs/exec.md §13):
`uart.tx(GPIO0, baud = 115200)` is a `Tx<baud>`, a UART as §4 says, so
`fmt.logger(uart.tx(GPIO0, baud = 115200))` logs through the hardware
UART and `gyr sim PROG.gyr --target rp2040` decodes the log from GPIO0
(test/rp2040/heartbeat.run.sim). **`hal.uart1`** (`std/hal/uart1/
uart1.arm.gyr`, a Cortex-M part's only) is UART1's transmitter the same
way, `uart1.tx(GPIO4, baud = 115200)` (TX on GPIO4, 8, 20 or 24), for a
program whose UART0 is taken: the ws2812 example's core 1 logs its frames
through it while core 0's console echoes UART0 (docs/drivers.md §9.5).

**`hal.usart`** (`std/hal/usart/usart.gyr`, the ATmega328P's): its USART0
as a UartTx, `usart.tx(PD1, baud = 38400)`: `UBRR0 = round(clock / (8 ×
baud)) − 1` with `U2X0`, the transmitter on, 8N1; `write` waits for
`UDRE0` with interrupts on and stores `UDR0`. It never suspends either.
Its type `Usart<baud>` is a UART as §4 says, so the table names its pin
and baud and `gyr sim` decodes it (docs/sim.md §8.6); the Uno's
programs log through it (docs/hw.md §10). The baud's error is not
checked: 38400 at 16 MHz is 0.16 % fast, 115200 2.1 %.

## 3. Log calls

`std/fmt/fmt.gyr`:

| item | what |
|---|---|
| `affine struct Log<T: UartTx> { tx: T }`, `logger(tx: T) -> Log<T>`, `close(l) -> T` | the logger and its sink |
| `#[format] trace`, `debug`, `info`, `warn`, `error` (each `(l: &mut Log<T>)`) | the levels |
| `start(l, id: u16)` | a record's ID, low byte first (`put_u16`) |
| `put_u8`, `put_u16`, `put_u32`, `put_u64`, `put_i8` … `put_i64`, `put_bool` | an argument in wire layout; `put_u8` is `l.tx.write(v).block()` |

`#[format]` marks a level; only the standard library may declare one
(`#[format] is for std.fmt's log levels; fn N is not in the standard
library`). A method call `R.LEVEL(F, A1, …, An)` of a `#[format]`
function is not a call of it: the type checker (`log_call`) checks it
and turns it into the record that sends it.

- `F` is a string literal, the format string. Its placeholders are `{}`
  (decimal; `true`/`false` for a bool), `{:x}` and `{:X}` (hexadecimal)
  and `{:b}` (binary); `{{` and `}}` are braces; escapes are the
  lexer's. Anything else after `{`, or a lone `}`, is an error that says
  where (`'{' at byte 0 of the format string starts no placeholder: …`,
  `a lone '}' at byte 2 …`). At most `FMT_MAX_TEXT` = 1024 bytes as
  written.
- The number of placeholders is the number of arguments (`the format
  string has 2 placeholders, and the call gives 1 argument`), at most
  `FMT_MAX_ARGS` = 16.
- Each argument is an integer of 8, 16, 32 or 64 bits, a `bool`, or a
  fixed-point `q<I,F>` of 8, 16 or 32 bits (docs/bytes.md §4): what a
  record carries. Not `usize`/`isize` (no wire layout), not the byte
  order types or `varint`, not structs (`log argument 1 is S; a record
  carries u8 .. u64, i8 .. i64, bool and q<I,F> of 8, 16 or 32 bits`); an
  untyped literal needs a type (`(5 as u16)`). A `q<I,F>` goes as its raw
  bits, the signed integer of its width (`put_i16(t as i16)` for doc.pdf's
  `temp: q<8,8>`), and the table keeps its type, so the decoder prints the
  number (task 22: log_temp logs a temperature as `21.500 C`).
- `R` is a variable or a field path (the record writes to it once per
  argument): `log through a variable or a field …` otherwise.

The call gets the next ID of the program's log table (from 1, in the
order the checker meets the calls; the same source gives the same IDs)
and a site in it: the ID, the level, `F` as written, the argument types,
`FILE:LINE:COL`. Then the call node becomes the block

```
{ R.start(ID); R.put_u16(A1); …; R.put_bool(An) }
```

(one `put_K` per argument, `K` its type; a `q<I,F>`'s is `put_iN(A as
iN)`), checked like any code, so
every later pass, `gyr ir`, `gyr size --why` and `gyr timing` see
ordinary calls. The format string is not in the image. At most
`FMT_MAX_SITES` = 4096 calls per program. A record's bytes go out one by
one, each with interrupts held off by the transmitter; a log call in a
handler that interrupts a record in main interleaves the two, which the
decoder resynchronises after (§6).

**What it costs** (measured, `test/fmt/size.gyr`, ATtiny85, opt size,
9600 baud). The soft UART's transmitter `__uart_tx_104` is 58 bytes; it
is the soft UART's, which a program pays for whether it logs or not (one
`tx.write(1).block()` alone: 72 bytes). The logger's own code is one
function, `fmt.put_u16` (or `fmt.start`, the same code), 28 bytes, which
sends each record's ID and every `u16`: it holds the logger and the
value across the first byte in registers the transmitter keeps
(docs/avr.md §6.9), so it needs no frame and no pushes. Everything else
is copied into the call sites: a program with one `log.info("alive")` is
78 bytes, 6 more than one write; each further call is about 8 bytes for
its ID, and each argument a few instructions per byte (`test/fmt/
size.gyr`: main, with the logger's setup and three calls, two of them with
a `u16`, is 68 bytes; the whole image 172). So the logger's fixed cost is
28 bytes, under doc.pdf's "~60 bytes of flash". (Two passes made that so:
`.block()` on a call that never suspends is the call, docs/async.md §10,
and stage flatten copies its larger callees into async functions only,
docs/passes.md §9.1.)

## 4. The soft UART of the table

The monitor reopens the port at the baud the program's soft UART
declares; the simulator decodes the logger's pin. Both come from the
table's `uart` line:

- the baud is the logger's: the value argument of its sink in the
  receiver's type `Log<SoftTx<baud>>` at the first log call;
- the pin is that of the call that made the sink at that baud: a UART is
  a struct whose first generic parameter is a value named `baud`
  (`SoftTx<baud>`, a serial port's `Usart<baud>`, `test/avr5/serial`),
  and its constructor claims its pin; the manifest pass, which evaluates
  every claimed pin (docs/manifest.md §7), records each UART a claiming
  call makes (`program.soft_tx`, at most 4) with its struct. The soft
  UART's bit time is checked there too (§2). With
  exactly one at the logger's baud, the line names its pin; with several
  at that baud, the one whose struct is the logger's sink's (UART0's
  `hal.uart.Tx` and UART1's `hal.uart1.Tx` at 115200 baud, the ws2812
  example's console and log); otherwise `-` (the monitor still has the
  baud; the simulator says it cannot decode).

A logger whose sink is not a soft UART has no `uart` line; `gyr flash
--monitor` then needs `--baud`.

## 5. The image's record (`PROG.fmt`)

`gyr build` writes it beside every image (`PROG.hex` → `PROG.fmt`, and
so beside a Cortex-M part's `PROG.bin` or `PROG.uf2`; none for an `-o`
that ends in none of them), `gyr flash` too, and `gyr
check --logs` prints it: what the host tools need to know about the
image and cannot read from its bytes — the part and the clock it is
built for, the logger's soft UART, and the log table:

```
# the image's record (docs/fmt.md §5): its part and clock, the log UART, and the log table: ID, level, source, format, argument types
fmt 1
part attiny85
clock 1000000
uart PB2 9600
1 info hello.gyr:15:5 "hello"
2 warn hello.gyr:16:5 "count = {} ({:x}), delta {}, ok {}" u16 u16 i8 bool
```

`#` lines are comments; `fmt 1` is the version, first; `part NAME` and
`clock HZ` (the configured clock, docs/manifest.md §13) at most once
each; `bootloader micronucleus ADDRESS` (hex) when the image is for that
bootloader (docs/hw.md §4), so that `gyr sim PROG.hex` runs it behind
its model (docs/sim.md §12); `uart PIN BAUD` (PIN `-` when unknown) at most once;
`console NAME` when the logger's sink is the part's console rather than a
UART (hal.usbjtag's port on an ESP part, `console usb-serial-jtag`,
docs/manifest.md §24.8): `gyr sim` decodes the console's bytes, `gyr
flash --monitor` reads the CDC port with no baud to give; then one line
per ID, from 1 up
without gaps: `ID LEVEL FILE:LINE:COL "FORMAT" TYPE…`, the format as
written between its quotes (escapes kept). A TYPE is one of the nine
(`u8` … `i64`, `bool`) or `qI.F`, a `q<I,F>` (`q8.8`), I ≥ 1 and I + F
8, 16 or 32. `fmt_read` reports a line
that breaks this at the line (`expected record 3 (the IDs count up from
1)`, a type that is not one of the nine, a count of types that is not
the count of placeholders).

## 6. The stream and the decoder

On the wire a record is its ID, low byte first, then each argument's
bytes in wire layout (little-endian; a bool is 0 or 1; a signed value
two's complement): docs/bytes.md's `to_bytes` of the value. Records
follow each other with nothing between them.

`fmt_decoder_feed(d, byte, t_ns)` is the decoder of both `gyr sim` and
`gyr flash --monitor` (in C, or in Gyr where meson.build links §10's; they
print the same bytes). It keeps the bytes of the record being read and
when each came:

- Two bytes are an ID. When the ID is in the table (1 to the number of
  sites), the record's length is 2 plus its argument sizes, and the line
  is printed once that many bytes are in: `TIME LEVEL TEXT`, TIME the
  arrival of the record's first byte in seconds to the microsecond
  (`12.345678`), LEVEL padded to five, TEXT the format string with its
  escapes decoded (`\u{…}` as UTF-8) and its placeholders filled. A
  `q<I,F>` in `{}` prints as raw / 2^F, rounded half up to the fewest
  decimals d with 10^d ≥ 2^F, which tell any two steps apart (`q<8,8>`:
  three, `21.500`, `-10.250`; `q<4,12>`: four); in `{:x}`, `{:X}` and
  `{:b}` its raw bits.
- **Resynchronisation.** When the two bytes are no ID (0, or above the
  table), or a complete record holds a value its types do not allow (a
  bool that is not 0 or 1), no record starts at the first byte: it is
  dropped, and the bytes after it, already read, are looked at again
  from the next one. Dropped bytes are reported once a record starts
  again, or at the end: `TIME ?     skipped N bytes that start no
  record`. So noise before the first record, a text line in front of a
  capture, or bytes from a half-sent record are skipped; a lost byte
  inside a record makes that record read the next record's bytes and is
  usually caught by a bad ID or bool, after which the stream realigns
  (`test/fmt/monitor_dropped.gyr`: the record with the lost byte is
  dropped and the next one delivered). A lost byte inside a record with
  no bool can instead be printed with wrong values before the decoder
  realigns: the stream has no checksum (the Tier 0 cost of a frame
  would be `bytes.frame`, docs/bytes.md §7).
- At the end of the stream a record cut short is reported (`record 3
  cut short: 4 of its 7 bytes came`, or `the stream ends inside a
  record's ID (1 byte)`).

`gyr sim` (docs/sim.md §9) prints the lines after its report, with the
prefix `log       `, timed by the simulator: the cycle at which the
record's first start bit fell, in the configured clock. The monitor
prints them without a prefix, timed as docs/flash.md §6 says.

### 6.1 Frames

A program can write std.bytes frames to its console instead of
deferred-log records (docs/bytes.md §7: the bytes and their CRC-8,
COBS-encoded, then a zero; the beacon of docs/beacon.md writes its
`Sample` so). `--frames` on `gyr sim` and on `gyr flash --monitor` puts
the same decoder in frame mode (`fmt_decoder_frames`): the stream is cut
at each zero, and each piece is a frame.

- A piece is COBS-decoded: each code byte c is followed by c - 1 bytes,
  and stands for a zero after them unless c is 0xFF or the piece ends
  there. It is a good frame when no run is cut short, at least one byte
  (the CRC) comes out, and the CRC-8 of all of them (CRC-8/SMBUS) is 0.
  The line is `TIME frame N bytes: hh hh …`, the N bytes without the CRC
  in hex, TIME the arrival of the piece's first byte as for a record.
- Any other piece is dropped with a line `TIME ?     frame dropped (N
  bytes): WHY`, WHY one of `a lone zero`, `a COBS run cut short`, `no CRC
  byte`, `its CRC-8 does not check`, `longer than FMT_FRAME_MAX (256)
  bytes`; its bytes and its zero count as dropped. The next piece starts
  after the zero: that is the resynchronisation, as std.bytes' `Framed`
  does it.
- At the end of the stream, bytes after the last zero are reported: `the
  stream ends inside a frame (N bytes)`.
- The summary counts frames: `# 120 frames, 0 bytes dropped; …`.

The log table is not used, but the monitor still names it, and takes its
baud for a capture's times: with neither a log UART in the table nor
`--baud`, a frame stream is timed at 115200 baud (a CDC port takes any).
`gyr sim --frames` reads the machine's USB-Serial-JTAG console, else the
log table's UART; the AVR simulator does not decode frames (an error
says so). Frames and records do not share a stream: a program that
writes frames writes no log records to the same port.

## 7. Limits

`FMT_MAX_SITES` (4096 log calls), `FMT_MAX_ARGS` (16 arguments),
`FMT_FRAME_MAX` (256 bytes of a COBS-encoded frame, §6.1),
`FMT_MAX_TEXT` (1024 bytes of format string), at most 4 soft UARTs
recorded for the table, `AVR_MAX_UARTS` (4 different bit times in an
image, docs/avr.md §6.9). Each is an error that names it.

Not in deferred logging (formatting on the part is §9): arguments other
than integers, `bool` and `q<I,F>`
(strings stay on the host by design; structs would need their layout in
the table), a
checksum per record, a timestamp sent by the part, a soft UART receiver,
pins outside port B.

## 8. Tests

| case | what |
|---|---|
| `test/fmt/hello.gyr` | Gyr source to decoded line in CI: four log calls (no argument; `u16` twice, `i8`, `bool`; `u32` in hex and decimal and a `u8` in binary; `{{ }}`, `\u{b5}`, a negative `i16`), sent on PB2 at 9600 baud, decoded by `gyr sim` |
| `test/fmt/monitor.gyr` | the same program through `gyr flash --dry-run --monitor --port hello.sim-capture`: the same four lines, from the bytes the simulator decoded (the capture starts with a text line that says so; the decoder skips it) |
| `test/fmt/monitor_dropped.gyr` | the capture with one byte lost: that record dropped, the next delivered |
| `test/fmt/frames.gyr` | `--frames` on a capture made by hand from docs/bytes.md §7: a text line dropped, a good `Sample`, one with a byte changed (its CRC-8 does not check), a negative temperature (§6.1) |
| `test/unit/test_fmt.c` (frames) | "123456789" with its check value 0xF4, a zero data byte, a bad CRC, a lone zero, a run cut short, a 254-byte run (code 0xFF), a frame too long and the one after it, the stream ending inside a frame |
| `test/fmt/table.gyr` | `gyr check --logs`: the table, five levels, a log call in a function the logger is passed to |
| `test/fmt/err_log.gyr`, `err_format.gyr`, `err_baud.gyr` | each refusal of §2 and §3 |
| `test/fmt/uart.gyr`, `uart.run.sim` | the transmitter at 1 MHz and 9600 baud: `gyr timing`'s exact cycles, and every edge of `U\n` asserted at its cycle, 104 apart |
| `test/fmt/mhz16/` | the same at 16.5 MHz (its gyr.toml) and 115200 baud, 143 cycles apart, and a log call decoded at that speed |
| `test/fmt/size.gyr` | the logger's flash cost, per function (§3) |
| `test/fmt/fixed.gyr` | `q<8,8>`, `q<1,7>`, `q<4,12>` and `q<16,16>` arguments decoded in the simulator, and `{:x}` of one (the table's `qI.F` types: `test/unit/test_fmt.c`) |
| `test/fmt/record/log16.run.sim` | `gyr sim PROG.hex` at the clock of the image's record (16.5 MHz, from `../mhz16`'s gyr.toml), decoding its log |
| `test/ir/uart_tx.gyr` | `intrinsic uart_tx` in the IR |

## 9. The buffer formatter (Tier 1)

doc.pdf: "formatter into a buffer (1)"; "`"hello" + name` is `fmt.write`,
not an operator"; the web server's `respond_fmt` "uses the Tier 1 buffer
formatter, about 1 KB of flash". The plan (task 63): "`fmt.write(&mut buf,
"…", args)` with `{}` and `{{`, integers, fixed point, `Str` and byte
slices, about 1 KB of flash, kept out of any Tier 0 build by the
capability rule."

### 9.1 What a program writes

```
use fmt

var line: [u8; 48] = [0; 48]
match fmt.write(&mut line, "{{\"seq\": {}, \"c\": {}}}", seq, temp) {
    Ok(n) => send(&line[0..n]),          // {"seq": 1234, "c": 21.500}
    Err(full) => ...,                     // full.needed bytes would have held it
}
let t: fmt.Text<16> = fmt.text("seq {}", seq)     // the text by value; t.bytes(), t.full
```

`std/fmt/write.gyr`, the module `fmt`'s second file:

| item | what |
|---|---|
| `#[format] write(buf: &mut [u8], body: fn(&mut Writer)) -> Result<usize, Full>` | formats into `buf` from its first byte. `Ok(n)`: the text is `buf[0..n]`. `Err(Full { needed })`: the text has `needed` bytes and `buf` holds the first `buf.len()` of them |
| `struct Full { pub needed: usize }` | the text did not fit |
| `struct Text<n: usize>`, `pub full: bool`, `bytes(t) -> &[u8]` | a text of at most `n` bytes by value; `full`: it was longer and is cut at `n` |
| `#[format] text<n: usize>(body: fn(&mut Writer)) -> Text<n>` | the formatted text; `n` from where the value goes, or `fmt.text(n = 64, "…", …)` |
| `struct Writer`, `add_str`, `add_u32`, `add_i32`, `add_u64`, `add_i64`, `add_bool`, `add_q` | where a format call writes, and the conversions (§9.3) |

**A full buffer is a result, never a trap.** The Writer counts every
byte of the text and stores those that fall inside the buffer; nothing is
written past `buf`, and `needed` is what `snprintf` would return. A
program that wants the text cut uses what the buffer holds.

`write` takes a slice: a `[u8; N]`, a part of one (`&mut b[4..20]`), the
bytes of a `[u8; ..N]` that are there. It does not append to a `[u8;
..N]`: the language has no way to hand out the spare capacity of one, and
`std.str`'s builders already append to growing arrays.

### 9.2 Format strings and arguments

A **format call** is a call of a `#[format]` function that is no log
level: one whose last parameter is a block on a Writer, `fn(&mut
Writer)`, or a `Text<n>` (`format_tail`). Only the standard library
declares one (§3's error); today `fmt.write`, `fmt.text`, and
`std.http`'s `respond_fmt`, `chunk_fmt` and `request_fmt` (docs/http.md).
Where the function declares that last parameter, the call gives a string
literal, the format string, and then its arguments:

- The format string is checked as a log call's is (`fmt_scan`): `{}`
  takes an argument, `{{` and `}}` are braces, escapes are the lexer's,
  and anything else after `{`, or a lone `}`, is an error that says
  where. The buffer formatter has `{}` alone: `{:x}`, `{:X}` and `{:b}`
  are the log's, which the host prints (`the buffer formatter has {}
  only: …`). At most `FMT_MAX_TEXT` bytes and `FMT_MAX_ARGS` arguments.
- As many arguments as placeholders (`the format string has 2
  placeholders, and the call gives 1 argument`), each given by position.
- Each argument has a conversion:

  | type | prints | as |
  |---|---|---|
  | `u8`, `u16`, `u32`, `usize` | decimal, no leading zeros | `add_u32(a as u32)` |
  | `i8`, `i16`, `i32`, `isize` | decimal, `-` when negative | `add_i32(a as i32)` |
  | `u64`, `i64`; `usize`, `isize` on a 64-bit host | the same | `add_u64(a)`, `add_i64(a)` (`a as u64`, `a as i64` for `usize`, `isize`) |
  | `bool` | `true`, `false` | `add_bool(a)` |
  | `f32`, `f64` (where they exist, with `use fmt.float`: §11.3) | the shortest text that reads back (`0.1`, `1e-45`, `NaN`) | `add_f32(a)`, `add_f64(a)` |
  | `q<I,F>` of 8, 16 or 32 bits | raw / 2^F to the fewest decimals d with 10^d ≥ 2^F, rounded half up: what §6's decoder prints (`q<8,8>`: `21.500`, `-10.250`) | `add_q((a as iN) as i32, F)` |
  | `[u8; N]`, `[u8; ..N]`, `&[u8]` in RAM or flash, a string literal | its bytes | `add_str(a)` (`&a` for an array by value) |

  `usize` goes as 32 bits on a part, whose address width is at most that,
  and as 64 on a 64-bit host (docs/host.md §7). Anything else
  is an error (`format argument 1 is Pair; the buffer formatter takes u8
  .. u64, i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, f64, and u8
  arrays and slices (a string)`); an untyped literal needs a type (`(5 as
  u16)`). **A value of type `Str` is not taken**: a `Str` does not say
  which memory its bytes are in (docs/avr.md §2), and nothing in the
  language reads one yet; text is `u8` slices, as in `std.str`. The
  plan's "`Str` and byte slices" is met by string literals and slices.

A format string that is not a literal where one must be is `fmt.write
takes a format string here, a string literal, then its arguments, …`.

### 9.3 What the checker makes of it

`format_call` replaces the format string and its arguments by what the
last parameter is, and the call is then checked like any other:

```
fmt.write(&mut line, "seq {} at {}", seq, temp)
    =>  fmt.write(&mut line) { w =>
            w.add_str("seq ")
            w.add_u32(seq as u32)
            w.add_str(" at ")
            w.add_q((temp as i16) as i32, 8)
        }
http.respond_fmt(&mut conn, 200, "application/json", "{}", n)
    =>  http.respond_fmt(&mut conn, 200, "application/json", fmt.text(n = 128) { w => w.add_u32(n) })
```

One conversion per piece, in order (`fmt_piece` walks the string: runs
of text with `{{` and `}}` as one brace and escapes as written, and
placeholders); each argument is evaluated once, where it stands. For a
`Text<n>` parameter the block is `text`'s, of the Text's own module, with
the parameter's `n`. So nothing reads a format string at run time, the
string's text is in flash once per piece, and a program pays for the
conversions it uses: one that never formats 64 bits has no 64-bit
division. A function with a block parameter is expanded where it is
called (docs/ir.md §4), so `write` and `text` leave no code of their own;
an async function cannot take a block, which is why `respond_fmt`
declares a `Text<n>`: the text is formatted before the call and passed by
value into the future.

A format function may also be called with its last argument as declared
(`fmt.write(&mut b) { w => … }`): that is the call as `format_call`
leaves it.

### 9.4 Tier 1: the capability rule

The formatter is kept out of a Tier 0 build. The first format call of a
program is recorded (`program.format_used`), and the manifest pass, which
has the part's `CAPS` (docs/manifest.md §17), refuses it on a part
without `datastacks` — the capability that says a part has RAM to spare,
the one the Tier 1 preset adds (docs/deps.md §7) and the one that picks
the full executor (docs/exec.md §14.1) — with the capability rule's
message (docs/dma.md §7), at the call:

```
fmt.write cannot be used on the attiny85: the buffer formatter needs datastacks, and the attiny85 does not have datastacks (its CAPS, docs/manifest.md §17); on a Tier 0 part, log through fmt.logger
```

The check is at the call and not a `REQUIRES` of the module because the
module `fmt` is also the Tier 0 logger: `use fmt` and `log.info(…)` stay
what they were on the ATtiny85. Without a device nothing is checked, as
for `REQUIRES`.

### 9.5 What it costs

`test/fmt/write/size.sh` builds `base.gyr` and `size.gyr` — the same
program without and with one `fmt.write` that uses every conversion but
the 64-bit ones (text, `u32`, `i32`, `bool`, a `q<8,8>`, a string) — and
takes the difference of their images, by `gyr size`. The numbers are
committed in `test/fmt/write/size.txt` and compared:

| part | base | with the format call | the formatter |
|---|---|---|---|
| RP2040 | 592 | 1465 | **873** |
| RP2350 | 344 | 1161 | **817** |
| ATmega328P | 170 | 1852 | 1682 |

The gate is doc.pdf's "about 1 KB": at most 1024 bytes on the RP2040 and
the RP2350. The ATmega328P's number is recorded and held to 2048: an
8-bit part pays for 32-bit division and for the 64-bit product `add_q`
rounds with. The 64-bit conversions add their division when a program
uses them, and only then.

### 9.6 Tests

| case | what |
|---|---|
| `std/fmt/tests/write.gyr` | under `gyr test` on the RP2040 (and the RP2350 in the suite): text and braces, escapes, every integer type at its limits, `bool`, `q<8,8>`, `q<1,7>`, `q<4,12>`, `q<16,16>` with the rounding and its carry, every string argument, a full buffer (the result, the bytes kept, nothing past the buffer), `Text<n>` and its `full`, arguments evaluated once and in order |
| `test/fmt/write/err_string.gyr`, `err_args.gyr` | each refusal of §9.2 |
| `test/fmt/write/err_tier0.gyr` | the capability rule on the ATtiny85 (§9.4) |
| `test/fmt/write/avr/` | the formatter on the ATmega328P's simulator: doc.pdf's JSON line, a negative `q<8,8>`, a `u64`, a buffer too small, out of the USART and compared byte for byte |
| `test/fmt/write/size.sh`, `size.txt` | §9.5 |
| `test/ir/format.gyr`, `test/types/ok_format_call.gyr`, `err_format_call.gyr` | the block a format call becomes, in the IR; its types |
| `test/unit/test_fmt.c` | `fmt_piece` |


## 10. The decoder in Gyr, and gyr's bootstrap

Phase 4 task 78. §6's decoder exists twice: in C (`src/fmt.c`, as since
Phase 1) and in Gyr (`std/fmt/decode/decode.gyr`, the module
`fmt.decode`). They are the same decoder line for line — the same
records, the same resynchronisation, the same frames (§6.1), the same
text byte for byte — and gyr links one of them. On a machine whose own
host the AArch64 backend builds for, it links the one in Gyr: gyr is
then the first program that calls Gyr code from its own binary.

### 10.1 `fmt.decode`

| item | what |
|---|---|
| `struct Decoder c { … }`, `new()` | the state of `struct fmt_decoder` that is not C's (the record and its bytes' times, the ID, the skipped bytes, the totals `records` and `dropped`, the frame, the prefix of at most `PREFIX_MAX` = 32 bytes), a `c` struct so that C holds it |
| `start(d, prefix, frames)` | a fresh stream: the prefix before each line, records or frames |
| `feed(d, table, b, t_ns, out) -> usize` | byte `b`, which came at `t_ns`: the lines it completes written into `out`, their length the result |
| `pump(d, table, out) -> usize` | the lines `feed` had no room for |
| `finish(d, table, t_ns, out) -> usize` | the end of the stream: a record or frame cut short reported |
| `crc8(b)`, `kind_size(k)`, `KIND_*`, `MAX_ARGS`, `RECORD_MAX`, `FRAME_MAX` | CRC-8/SMBUS, the wire sizes, src/fmt.h's limits |
| `pub extern "C" fn gyr_fmt_start`, `gyr_fmt_feed`, `gyr_fmt_pump`, `gyr_fmt_finish` | the same four for C (docs/export.md §1) |

`feed` runs §6's loop. Before it writes a record's line it checks that
`out` has room for the longest line that record can make (twice the
prefix, 160 bytes for the time, the level and a skipped line before it,
the format as written and 64 bytes a value); when it has not, and `out`
holds a line already, it stops with `d.more` set, and the caller writes
out what it has and calls `pump`, which goes on where `feed` stopped. A
byte past `out` is dropped, never written; with §10.3's 16 KB buffer
none is.

### 10.2 The table as bytes

The decoder reads the log table (§5) as bytes, which C makes once per
decoder from its `struct fmt_table` (`fmt_table_bytes`, in the table's
arena): a u32 N, N u32 offsets from the table's start, then per site its
level, its argument count n, n kinds (src/fmt.h's `enum fmt_kind`), n
fraction bits, a u16 length and the format string as written;
little-endian. An empty table (frames, a capture without one) is the
four bytes of N = 0.

### 10.3 The bootstrap (meson.build)

`meson.build` compiles every `src/*.c` but `main.c` and `fmt.c` once
(`gyr_core`), then:

1. **Stage 0** links them, `main.c` and `src/fmt.c` with its C decoder
   into gyr (`gyr-c` when a stage 1 follows).
2. On macOS on AArch64 or Linux on AArch64 (meson's host machine, which
   can run what it builds), stage 0 builds
   `std/fmt/decode/decode.gyr` with `gyr build --lib --host
   macos-aarch64` (or `linux-aarch64`) into a relocatable object for this
   machine, a Mach-O `MH_OBJECT` or an ELF64 `ET_REL`, and its header
   `decode.h` (docs/export.md §10), a custom target that depends on
   stage 0 and on the files of `std/` (listed when meson configures).
3. `src/fmt.c` is compiled again with `-DGYR_DECODER` (and the header's
   directory): its C decoder is left out, and `fmt_decoder_init`,
   `fmt_decoder_frames`, `fmt_decoder_feed` and `fmt_decoder_finish` hand
   each byte to `gyr_fmt_feed` (with the table's bytes and a 16 KB
   buffer, `FMT_GYR_OUT`), write what comes back to the decoder's
   stream, call `gyr_fmt_pump` while `more` is set, and keep the totals
   in step (callers read and set `records` and `dropped`). The Gyr state
   lives in `struct fmt_decoder` itself (`FMT_GYR_STATE` = 2048 bytes,
   checked by a `_Static_assert` against the header's `sizeof(Decoder)`).
4. The final gyr links `gyr_core`, `main.c`, that `fmt.c` and
   `decode.o`.

Elsewhere — an x86-64 machine (CI's), `-Ddecoder=c` (`GYR_C_DECODER=1`
to `test/meson.sh`), a coverage build (`-Db_coverage=true`, so that
`src/fmt.c`'s floors count the C decoder the suite runs) — stage 0 is the
final gyr. The ground rule holds: the only tools beyond the C compiler
are meson and ninja to drive it and gyr itself. Where there are two
stages, stage 0 stays beside the final gyr as `gyr-c`, and the unit test
is linked both ways (`test_fmt` against the Gyr decoder, `test_fmt_c`
against the C one).

`gyr --version` says which decoder it links, on its second line:

```
gyr 0.0.0 (58b0b6fd06e1)
log decoder: std.fmt.decode (Gyr, built by stage 0 for macos-aarch64)
```

or `log decoder: src/fmt.c (C)` (`fmt_decoder_impl`).

### 10.4 The swap's evidence

`test/fmt/decoder/run.sh GYR ROOT [GYR_C]` (in `./test/run.sh` as
`fmt:decoder`): `gyr --version` names the Gyr decoder where the
bootstrap runs (elsewhere the script says so and stops), stage 0 names
the C one, and then gyr's output with each decoder is compared byte for
byte:

- the committed captures through `gyr flash --dry-run --monitor`:
  `test/fmt/hello.sim-capture`, `dropped.sim-capture`, `frames.capture`;
- the programs of the committed simulator logs (Phases 1-3), each run by
  stage 0 for a short while (`FULL=1`: as long as the committed log,
  but for the ws2812 log, whose ten minutes of two cores take hours;
  `FULL=2` runs that too)
  with `--log` and `--capture` (docs/sim.md §9.7), the capture decoded by
  both through `--monitor`; both `--log`s and both monitors compared, and
  the records against the committed log's first ones (with `FULL`, all
  of them): the Phase 2 gate's ws2812 frame log on the RP2350, the C3
  beacon's and the deep-sleep beacon's frames (`--frames`), the
  ATtiny85's and the ATmega328P's heartbeats, the SHT40's and the AHT20's
  log_temp;
- `test/fmt/decoder/gen.c`'s streams for three seeds: a table of 200
  sites (every level, 0 to 16 arguments of every kind and q width, every
  placeholder, every escape, braces) and 20 000 events (records with edge
  and random values, noise, IDs out of the table, bools of 2 to 255,
  records with a byte lost, a record cut short at the end), and 3 000
  frames good and bad (every reason of §6.1, runs of 254 bytes, frames
  too long, lone zeros, one cut short): about 27 000 lines and 1.8 MB of
  text each, through `--monitor`.

Measured (this Mac, 2026-11-26): 32 of 32 identical (the ASan build
too), and with `FULL=1` 32 of 32 over the whole logs (the beacons' 600
s, the heartbeats' 1211 records each; 64 s in all); `FULL=2` (the ws2812
log's ten minutes) was not run to its end. On linux-aarch64 (a Debian
container, gyr built by gcc, clang, and gcc with ASan) 32 of 32. The
Gyr decoder is as fast as the C one (20 000 records in 0.05 s either
way).

### 10.5 Tests

| case | what |
|---|---|
| `test/fmt/decoder/run.sh`, `gen.c` | §10.4 |
| `std/fmt/tests/decode.gyr` | `fmt.decode` driven from Gyr under `gyr test` (the simulator, and natively): a record after noise, a record cut short, frames good and bad |
| `test/unit/test_fmt.c` | the decoder's unit cases against whichever decoder gyr links (`test_fmt`) and against the C one (`test_fmt_c`, where they differ) |
| `test/export/host.sh` | the library objects the bootstrap rests on (docs/export.md §10.4) |
| every `gyr sim` and `--monitor` golden of the suite | run against the Gyr decoder wherever the bootstrap runs |

## 11. Floats

Phase 4 task 78: the shortest decimal that reads back as the same
binary32 or binary64, for `fmt.write` and any sink.

### 11.1 `fmt.ryu`

`std/fmt/ryu/ryu.gyr` is Ryu (Ulf Adams, PLDI 2018) on bit patterns: no
float type is needed, so it runs alike on every part and host, and an
f64 can be formatted from its bits before the language has the type
everywhere.

| item | what |
|---|---|
| `struct Decimal { digits: u64, exp: i32, neg: bool }` | digits × 10^exp, the fewest digits that read back, no trailing zero (0 for a zero) |
| `d2d(bits: u64)`, `f2d(bits: u32)` | the shortest decimal of a finite binary64 / binary32 (the binary32's own interval: 0.1f is 1 × 10^-1, not 0.10000000149011612) |
| `kind64`, `kind32`, `enum Kind { Finite, Zero, Inf, NaN }` | what a bit pattern holds |
| `format64(bits, out)`, `format32(bits, out) -> usize` | the text, its length the result (bytes past `out` counted, not written; at most 24 and 15 are needed) |

The algorithm is the paper's `d2d`: the value's interval of decimals
that round to it (its bounds two bits finer, the ends accepted when the
mantissa is even), scaled by a power of ten through a 125-bit
multiplier, then digits removed while the interval still holds a shorter
decimal, the last removed digit (and whether everything after it was
zero) deciding the rounding, half to even. One core serves both widths:
binary32 goes through it with its own mantissa, exponent and interval,
which the 125-bit multipliers cover with room to spare. The 64 × 64 →
128-bit products are made of 32-bit halves (Gyr has no `u128`).

**The text** is Rust's `Debug` form, which always reads back as a float
and says it is one: `NaN`, `inf`, `-inf`, `0.0`, `-0.0`; a value at
least 1e-4 and below 1e16 in decimal notation (`123.0`, `0.0001`,
`3.141592653589793`, `281474980000000.0`); any other in scientific
notation, the digits with a point after the first when there are
several, then `e` and the exponent (`1e16`, `1.5e-7`, `5e-324`,
`1.7976931348623157e308`).

### 11.2 The multipliers

`std/fmt/ryu/tables.gyr` holds Ryu's `DOUBLE_POW5_INV_SPLIT` (`POW5_INV`,
342 entries: ⌊2^(⌈log2 5^i⌉ − 1 + 125) / 5^i⌋ + 1) and
`DOUBLE_POW5_SPLIT` (`POW5`, 326 entries: 5^i shifted to 125 bits), each
entry its low and high word: 10.7 KB of flash constants, made by
`tools/ryu_tables.c` (a bignum of 32-bit limbs, libc only;
built by meson beside gyr: `build/ryu_tables >
std/fmt/ryu/tables.gyr`). Its first entries are the paper's.

### 11.3 `fmt.write`'s floats

A format argument of type `f32` takes the conversion `add_f32`, of type
`f64` `add_f64` (`format_arg` and `float_call` in `src/check.c`; §9.2's
table gains the two rows, and its refusal names `f32, f64`): the
Writer's own when its module has one (fmt.sink's, §11.5), else the
module `fmt.float`'s, `add_f32(w, a)`, which the program imports (`use
fmt.float`); without it the argument is an error (`format argument 1 is
f32: formatting a float needs `use fmt.float``). fmt.float is a module of
its own so that a program that formats no float loads neither it nor
fmt.ryu's tables. `std/fmt/float/float.gyr`:

| item | what |
|---|---|
| `f32_bits(v: f32) -> u32`, `f64_bits(v: f64) -> u64` | the bit pattern, by arithmetic: v scaled into [1, 2) by powers of two (exact both ways), the significand converted exactly (a subnormal's as v × 2^149 or × 2^1074); a NaN is the quiet NaN |
| `add_f32_bits(w, bits)`, `add_f64_bits(w, bits)` | the text of §11.1 |
| `add_f32(w, v)` | `add_f32_bits(w, f32_bits(v))` |
| `add_f64(w, v)` | **the shim for task 77**: `add_f64_bits(w, f64_bits(v))` |

An f32 exists only on a part with `CAPS.fpu32` (the RP2350) and on the
hosts, an f64 only on the hosts (docs/ir.md §2.6): elsewhere none of
this is reached, so none of it is lowered (and the eager lowering of
`gyr ir` leaves the functions whose signature names the float alone,
docs/ir.md §8). **The f64 shim.** The f64
type is Phase 4 task 77's; this task formats f64 values through their
bits. Until the type gives its bits directly, `add_f64` computes them
with `f64_bits`' arithmetic, which is exact; wiring task 77's f64 is
replacing `f64_bits(v)` in that one function (`fmt.sink.add_f64` calls
it), and the checker already sends an f64 argument there.

### 11.4 The tables of 10 000 values

`test/fmt/ryu/tests/f64.txt` and `f32.txt` are 10 000 random binary64
and 10 000 random binary32 bit patterns (uniform over the finite
non-zero values: every exponent, subnormals among them) with their
shortest decimals, a line each: `BITS DIGITS EXP`.
`test/fmt/ryu/table.c` made them with the host's libc alone (`table 64
10000 1`, `table 32 10000 2`): for p = 1, 2, … the value printed with
`%.*e` to p digits (correctly rounded: the nearest p-digit decimal) and
read back with `strtod`/`strtof`; the first p that reads back gives the
digits. `test/fmt/ryu/tests/table.gyr` (`gyr test --host`) compares every
line with `d2d`/`f2d` (digits, exponent, sign) and checks that 2 000
texts of `format64` hold the table's digits; `test/fmt/ryu/run.sh` runs
it on each AArch64 host that runs here, `print.gyr` against `print.out`
(§11.5), and makes the tables again with this machine's libc, which must
give the same bytes.

Measured (2026-11-26, macOS's libc, and glibc in a container): 10 000 of
10 000 doubles and 10 000 of 10 000 floats equal, on macos-aarch64 and on
linux-aarch64; the tables made again byte for byte by both libcs.

### 11.5 `fmt.sink`: any sink, stdout among them

`std/fmt/sink/sink.gyr` (`use fmt.sink`):

| item | what |
|---|---|
| `trait Write { fn write(&mut self, data: &[u8]) -> bool }` | a byte sink: all of data, or false |
| `#[format] print<S: Write>(sink: &mut S, body: fn(&mut Writer<S>)) -> Result<usize, usize>` | a format call into the sink: `Ok(n)`, the text's n bytes went to it; `Err(n)`, it failed after n |
| `struct Writer<S: Write>` | the sink and up to `CHUNK` = 128 bytes not yet handed to it |
| `add_str`, `add_bool`, `add_u32`, `add_i32`, `add_u64`, `add_i64`, `add_q`, `add_f32`, `add_f64` | the conversions: fmt.write's, each piece made through `fmt.writer` over a small buffer and handed on |

A print collects the text in its 128 bytes and writes them to the sink
whenever they are full and at its end, so a text of any length needs no
buffer of its length; after a failure nothing more is written. `std.os`'s
`stdio.stdout()` and `stdio.stderr()` are sinks (docs/os.md §6):

```
use fmt.sink
use os.stdio
var out = stdio.stdout()
let _ = sink.print(&mut out, "{} of {} done, {} s\n", k, n, t)
```

The checker takes `print`'s block as it takes `write`'s: `format_tail`
looks for a last parameter `fn(&mut Writer…)`, whichever module's
`Writer` it is. `fmt.writer(buf)` and `fmt.written(w)`
(`std/fmt/write.gyr`) are what the sink's conversions call.

### 11.6 Tests

| case | what |
|---|---|
| `std/fmt/tests/ryu.gyr` | under `gyr test` in the simulator (the RP2040, no float in hardware): specials, values binary cannot hold, the layout's edges, the range's ends, `d2d`'s decimals, binary32, a short buffer |
| `test/fmt/write/float.gyr` | `fmt.write` of f32 values on the RP2350's simulator, `fmt.float.f32_bits` of every kind |
| `test/fmt/ryu/run.sh`, `table.c`, `tests/table.gyr`, `tests/*.txt` | §11.4 |
| `test/fmt/write/err_float.gyr` | a float formatted without `use fmt.float` |
| `test/fmt/ryu/print.gyr`, `print.out` | `fmt.sink.print` to stdout and to a sink of the program's own (pieces of 128 bytes, a failing sink), every conversion, f32 and f64, `fmt.write` and a full buffer, natively |
| `tools/ryu_tables.c` | §11.2 |
