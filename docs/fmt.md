# std.fmt — deferred logging, the soft UART under it, and the log table

This file is the spec of Phase 1's deferred logging (task 20): the
modules `std/fmt/fmt.mt` (`use fmt`) and `std/hal/uart/uart.mt` (`use
hal.uart`), the trait `hal.traits.UartTx`, what the type checker does
with a log call (`src/check.c`, `log_call`), the log table and its text
form, and the one decoder `mote sim` and `mote flash --monitor` share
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
mote timing"). The plan (task 20): "`--monitor` then reopens the port at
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
call's ID and its arguments; `mote build` writes the table that gives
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
call rx.read().block(), which spins on the spot and is reported by mote
size." So `write` is async: a task writes `await tx.write(b)`, plain code
`tx.write(b).block()`. The soft UART's `write` completes immediately: it
never suspends, so async lowering makes both the plain call of the
transmitter (docs/async.md §10): the async signature costs nothing, and
`mote size --traps` still lists each `.block()`.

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
UART and `mote sim PROG.mt --target rp2040` decodes the log from GPIO0
(test/rp2040/heartbeat.run.sim). **`hal.uart1`** (`std/hal/uart1/
uart1.arm.mt`, a Cortex-M part's only) is UART1's transmitter the same
way, `uart1.tx(GPIO4, baud = 115200)` (TX on GPIO4, 8, 20 or 24), for a
program whose UART0 is taken: the ws2812 example's core 1 logs its frames
through it while core 0's console echoes UART0 (docs/drivers.md §9.5).

**`hal.usart`** (`std/hal/usart/usart.mt`, the ATmega328P's): its USART0
as a UartTx, `usart.tx(PD1, baud = 38400)`: `UBRR0 = round(clock / (8 ×
baud)) − 1` with `U2X0`, the transmitter on, 8N1; `write` waits for
`UDRE0` with interrupts on and stores `UDR0`. It never suspends either.
Its type `Usart<baud>` is a UART as §4 says, so the table names its pin
and baud and `mote sim` decodes it (docs/sim.md §8.6); the Uno's
programs log through it (docs/hw.md §10). The baud's error is not
checked: 38400 at 16 MHz is 0.16 % fast, 115200 2.1 %.

## 3. Log calls

`std/fmt/fmt.mt`:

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
every later pass, `mote ir`, `mote size --why` and `mote timing` see
ordinary calls. The format string is not in the image. At most
`FMT_MAX_SITES` = 4096 calls per program. A record's bytes go out one by
one, each with interrupts held off by the transmitter; a log call in a
handler that interrupts a record in main interleaves the two, which the
decoder resynchronises after (§6).

**What it costs** (measured, `test/fmt/size.mt`, ATtiny85, opt size,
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
size.mt`: main, with the logger's setup and three calls, two of them with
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

A logger whose sink is not a soft UART has no `uart` line; `mote flash
--monitor` then needs `--baud`.

## 5. The image's record (`PROG.fmt`)

`mote build` writes it beside every image (`PROG.hex` → `PROG.fmt`, and
so beside a Cortex-M part's `PROG.bin` or `PROG.uf2`; none for an `-o`
that ends in none of them), `mote flash` too, and `mote
check --logs` prints it: what the host tools need to know about the
image and cannot read from its bytes — the part and the clock it is
built for, the logger's soft UART, and the log table:

```
# the image's record (docs/fmt.md §5): its part and clock, the log UART, and the log table: ID, level, source, format, argument types
fmt 1
part attiny85
clock 1000000
uart PB2 9600
1 info hello.mt:15:5 "hello"
2 warn hello.mt:16:5 "count = {} ({:x}), delta {}, ok {}" u16 u16 i8 bool
```

`#` lines are comments; `fmt 1` is the version, first; `part NAME` and
`clock HZ` (the configured clock, docs/manifest.md §13) at most once
each; `bootloader micronucleus ADDRESS` (hex) when the image is for that
bootloader (docs/hw.md §4), so that `mote sim PROG.hex` runs it behind
its model (docs/sim.md §12); `uart PIN BAUD` (PIN `-` when unknown) at most once; then one line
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

`fmt_decoder_feed(d, byte, t_ns)` is the decoder of both `mote sim` and
`mote flash --monitor`. It keeps the bytes of the record being read and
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
  (`test/fmt/monitor_dropped.mt`: the record with the lost byte is
  dropped and the next one delivered). A lost byte inside a record with
  no bool can instead be printed with wrong values before the decoder
  realigns: the stream has no checksum (the Tier 0 cost of a frame
  would be `bytes.frame`, docs/bytes.md §7).
- At the end of the stream a record cut short is reported (`record 3
  cut short: 4 of its 7 bytes came`, or `the stream ends inside a
  record's ID (1 byte)`).

`mote sim` (docs/sim.md §9) prints the lines after its report, with the
prefix `log       `, timed by the simulator: the cycle at which the
record's first start bit fell, in the configured clock. The monitor
prints them without a prefix, timed as docs/flash.md §6 says.

## 7. Limits

`FMT_MAX_SITES` (4096 log calls), `FMT_MAX_ARGS` (16 arguments),
`FMT_MAX_TEXT` (1024 bytes of format string), at most 4 soft UARTs
recorded for the table, `AVR_MAX_UARTS` (4 different bit times in an
image, docs/avr.md §6.9). Each is an error that names it.

Not in Phase 1: formatting on the part (doc.pdf's "formatter into a
buffer (1)"), arguments other than integers, `bool` and `q<I,F>`
(strings stay on the host by design; structs would need their layout in
the table), a
checksum per record, a timestamp sent by the part, a soft UART receiver,
pins outside port B.

## 8. Tests

| case | what |
|---|---|
| `test/fmt/hello.mt` | Mote source to decoded line in CI: four log calls (no argument; `u16` twice, `i8`, `bool`; `u32` in hex and decimal and a `u8` in binary; `{{ }}`, `\u{b5}`, a negative `i16`), sent on PB2 at 9600 baud, decoded by `mote sim` |
| `test/fmt/monitor.mt` | the same program through `mote flash --dry-run --monitor --port hello.sim-capture`: the same four lines, from the bytes the simulator decoded (the capture starts with a text line that says so; the decoder skips it) |
| `test/fmt/monitor_dropped.mt` | the capture with one byte lost: that record dropped, the next delivered |
| `test/fmt/table.mt` | `mote check --logs`: the table, five levels, a log call in a function the logger is passed to |
| `test/fmt/err_log.mt`, `err_format.mt`, `err_baud.mt` | each refusal of §2 and §3 |
| `test/fmt/uart.mt`, `uart.run.sim` | the transmitter at 1 MHz and 9600 baud: `mote timing`'s exact cycles, and every edge of `U\n` asserted at its cycle, 104 apart |
| `test/fmt/mhz16/` | the same at 16.5 MHz (its mote.toml) and 115200 baud, 143 cycles apart, and a log call decoded at that speed |
| `test/fmt/size.mt` | the logger's flash cost, per function (§3) |
| `test/fmt/fixed.mt` | `q<8,8>`, `q<1,7>`, `q<4,12>` and `q<16,16>` arguments decoded in the simulator, and `{:x}` of one (the table's `qI.F` types: `test/unit/test_fmt.c`) |
| `test/fmt/record/log16.run.sim` | `mote sim PROG.hex` at the clock of the image's record (16.5 MHz, from `../mhz16`'s mote.toml), decoding its log |
| `test/ir/uart_tx.mt` | `intrinsic uart_tx` in the IR |
