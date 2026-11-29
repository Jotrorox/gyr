# Affine DMA — the specification of `hal.dma`, `hal.traits`' DMA part, and the compiler support they rest on

doc.pdf: "affine DMA buffers with ownership transfer to the controller";
the plan's task 37: "dma.start(buf) consumes the buffer and returns a
Transfer<Running>; await transfer.done() returns the buffer, and no code
can touch it in between because it is not there to touch. The completion
interrupt wakes the executor through the standard waker slot. A cache
hook in the manifest … is called at the handoff and the return … DMA
channels are budgeted like pins and program slots."

| piece | file | spec |
|---|---|---|
| `DmaDir`, `DmaTarget`, `DmaBuf<T>`, `trait Dma` | `std/hal/traits/traits.gyr` | §1, §2, §4 |
| `hal.dma`: channels, transfers, the trait's methods | `std/hal/dma/dma.arm.gyr` (`dma.gyr` elsewhere: §7) | §2–§4 |
| `hal.dma.irq`: `DMA_IRQ_0`, the waker slots | `std/hal/dma/irq/irq.arm.gyr` | §4 |
| `hal.dma.mem`: memory-to-memory copies | `std/hal/dma/mem/mem.arm.gyr` (`mem.gyr`) | §2 |
| a UART as a DMA's other end | `std/hal/uart/uart.arm.gyr` (`tx_dma`, `rx_dma`) | §2 |
| a program stream as one | `std/hal/engines/pio/hal.gyr` (`dma_to`, `dma_from`), `src/check.c`, `src/ir_lower.c` | §2, docs/program.md §14.4 |
| claims of channels and statics | `src/manifest.c` | §1, §3, docs/manifest.md §7 |
| "moved into" | `src/affine.c` | §1 |
| `addr_of` | `src/ir_lower.c` | §2 |
| `REQUIRES` | `src/modreq.c` | §7 |
| the part's facts and hooks | `std/hal/devices/rp20x0/manifest.gyr` | §5, §6 |
| the simulator's DMA | `src/sim_dma.c`, `src/sim_rp2.c` (the PL011's DREQs) | docs/sim_rp2.md §13 |

## 1. Buffers: a claimed static behind an affine handle

Gyr has no heap; long-lived memory is a `static var`. A static the DMA
may own is **claimed** for it, as a pin is claimed (docs/manifest.md §7):

```
static var MSG: [u8; 6] = b"hello\n"
let msg = dma.buffer(&mut MSG)          // DmaBuf<u8>
```

`dma.buffer`, `buffer16` and `buffer32` (bytes, halfwords, words; each
passes its claim on to `hal.traits`' `dma_buffer`, `dma_buffer16`,
`dma_buffer32`) are `#[claim(s)]` functions whose parameter is a `&mut`
slice: at every call the argument must be `&mut NAME` of a `static var`;
each static is claimed once in the whole program (`static 'BUF' already
claimed by `b``, with a note at the first claim); and **after the claim
nothing in the program may name the static** — every other use of its
name, in any function of any module, is an error at the use (`static
'BUF' is claimed by `b`, so nothing else may use it: reach it through
`b``, with a note at the claim). So the handle the claim gave is the only
way to the memory.

`DmaBuf<T>` (`hal.traits`) is an `affine struct` holding the slice and
the element size, both private. Its methods copy elements in and out and
never hand out a reference into the buffer: `len()`, `size()` (bytes an
element), `addr()` (the bus address of element 0, a number: nothing can
be reached through it), `get(i)`, `set(i, v)`, `fill(v)`, `write(at,
src)` (from a slice), `read(at, dst)` (into one). So no reference into a
buffer can outlive the handle, and a transfer that takes the handle by
value takes every way to the memory with it: **it is not there to
touch**. A use of the handle after it moved into a transfer is the affine
check's use-after-move, worded for it (`src/affine.c`): when the value
was consumed by an expression that initialises a binding holding an
affine value, the error names that binding:

```
err_use.gyr:13:5: error: 'msg' is used after it moved into 't', which holds it now; it is not there to use until 't' gives it back
err_use.gyr:12:22: note: 'msg' moves into 't' here
```

(Other moves keep Phase 1's `'x' is used after it was consumed`.) A
buffer is given up for good with `.leak()`: its static stays claimed and
is never reached again. A static longer than one channel's transfers
(the manifest's `DMA_COUNT_MAX`) is refused at its claim (`static 'LONG'
has 8 elements, more than the 4 transfers one DMA channel makes
(DMA_COUNT_MAX)`; neither RP2 part can have one: their SRAM is smaller
than their limits).

## 2. Transfers

A peripheral's HAL hands the DMA its end as a **`DmaTarget`**
(`hal.traits`): the data register's bus address, the DREQ number that
paces the channel (0x3F: unpaced) and a `DmaDir` (`ToPeripheral`:
memory is read, the register written; `FromPeripheral`: the other way).
So `hal.dma` names no peripheral:

| target | from | what |
|---|---|---|
| `tx.tx_dma()` | `hal.uart` (`Tx<baud>`) | UART0's `DR`, TX DREQ (a free place in the TX FIFO); sets `UARTDMACR.TXDMAE` |
| `rx.rx_dma()` | `hal.uart` (`Rx`) | UART0's `DR`, RX DREQ (a byte in the RX FIFO); sets `RXDMAE` |
| `h.tx.dma_to()` | a loaded program's `in` stream | machine M's `TXF M`, DREQ `DREQ_PIOB + M` (docs/program.md §14.4) |
| `h.rx.dma_from()` | an `out` stream | `RXF M`, DREQ `DREQ_PIOB + 4 + M` |

`hal.dma` (all generic over the element type `T` and the channel `n`, so
each instance folds to its channel's registers):

| call | what |
|---|---|
| `start(ch, buf, at) -> Transfer<T, n>` | the channel and the buffer move into the transfer; `dma_handoff` (§5), the channel's `INTR` bit cleared and its `INTE0` bit and `DMA_IRQ_0` turned on, then `dma_go`: `READ_ADDR`, `WRITE_ADDR`, `TRANS_COUNT` = the buffer's length, `CTRL_TRIG` (`EN`, `DATA_SIZE` of the element, the memory side incrementing, `TREQ_SEL` the target's DREQ, `CHAIN_TO` itself) |
| `t.finished() -> bool`, `t.moved() -> u32` | its `INTR` bit; the elements moved so far (the length less `TRANS_COUNT`) |
| `await t.wait()` | until it finishes; borrows the transfer (§8) |
| `await t.done() -> (DmaBuf<T>, Channel<n>)` | until it finishes, then the interrupt turned off and acknowledged, `dma_return` (§5), and the buffer and the channel back: doc.pdf's `await transfer.done()` |
| `t.abort() -> (DmaBuf<T>, Channel<n>, u32)` | its `INTE0` bit off, `CHAN_ABORT`, until the channel is no longer busy, then as `done` with the elements moved (a receive's count) |

`Transfer<T, n>` is doc.pdf's `Transfer<Running>`: a value of it is a
running transfer, and it has no other state, since `done` and `abort`
consume it. It is affine: dropping one (`this drops a value of affine type
Transfer<u8, 0>; pass it on, close it or call .leak()`) is the affine
check's error, as a dropped future is.

`hal.dma.mem.copy(ch, src, dst) -> Copy<T, n>` copies `src` into `dst`
(as many elements as the shorter holds), unpaced, both buffers held;
`await c.done() -> (DmaBuf<T>, DmaBuf<T>, Channel<n>)`. Its own module,
since a module has one `done`.

Element sizes are 8, 16 and 32 bits, from the buffer's claim. A paced
peripheral end is written or read at its register's address with the
element's size (the RP2 bus replicates a narrow write, docs/sim_pio.md
§9); the DMA moves a program stream's words as they are, so a stream that
shifts left wants them shifted already (`push`'s `adj`).

**`addr_of`.** `DmaBuf.addr()` is `addr_of(&s[0])`, an `#[intrinsic] fn
addr_of<T>(r: &T) -> u32` private to `hal.traits`: the lowering makes it
a `cast` of the reference to `usize` (and to `u32`), no built-in of its
own (`intrinsic_call`, `src/ir_lower.c`).

## 3. Channels: claimed like pins

`dma.channel(DMA0) -> Channel<0>` claims a channel: `#[claim(c)]` with a
parameter of type `hal.device.DmaChannel<n>`, whose argument must be one
of the manifest's constants `DMA0` … (or the caller's own claim
parameter). Each channel is claimed once per program, counted per call
site like pins (`DMA3 already claimed by `tx_ch``, note `DMA3 is first
claimed here`); the claim is kept on `manifest.claims` with port 0xFF and
the channel's number as its bit. The channels a part has are the
constants its manifest declares (`DMA_CHANNELS`: 12 on the RP2040, 16 on
the RP2350), so `DMA12` on the RP2040 is an undefined name. The claim
takes the DMA out of reset. `Channel<n>` is affine and only `hal.dma`
makes one; a transfer holds its channel, so one channel never runs two
transfers.

## 4. Completion: the waker slot, either executor; the trait

`hal.dma.irq` owns `pub static DONE: [Atomic<u8>; DMA_CHANNELS]`, one
waker slot per channel (docs/exec.md §14.3, §14.5), and `DMA_IRQ_0`'s
handler: it reads `INTS0`, turns those channels' `INTE0` bits off (their
`INTR` bits stay set) and, on the full executor, `fire`s each one's slot;
on the micro executor it calls `event.wake()`. `wait` and `done`
register in `DONE[n]` **before** they test the channel's `INTR` bit, so
a completion between the test and the sleep still wakes the task. The
module is bound by its `wanted()`, which the (non-generic) buffer claims
call: a program with a DMA buffer has the handler. The two-waiters check
(docs/exec.md §14.6) sees `@hal.dma.irq.DONE[n]` with `n` a constant.

**`hal.traits.Dma`** is the contract a driver is written against:
`async fn send(&mut self, buf: DmaBuf<u8>, to: DmaTarget) -> DmaBuf<u8>`
and `receive(&mut self, buf, at)`: the buffer moves into the future and
comes back when every byte has moved. `hal.dma.Channel<n>` implements it
(`send`, `receive`: `start` and `done` in one wait). A borrowed channel is
not in a transfer (a transfer holds its channel), so its twin starts one;
two futures made from one `&mut Channel` (which Gyr does not stop) find
the channel in use and trap (`unwrap`). Trait methods cannot be generic
in Gyr, so the trait is byte-wide; `hal.dma` itself takes any element.

## 5. The cache hooks

Every part's manifest gives two hooks, reached through the device prelude
(docs/manifest.md §14): `dma_handoff(addr: u32, len: u32, writes: bool)`
and `dma_return(addr, len, writes)` — the buffer's bus address, its
length in bytes, and whether the DMA writes it. `start` (and `copy`, for
each buffer) calls `dma_handoff` before the channel may touch the buffer
(before its `INTE0` bit and its registers); `done` and `abort` (and
`Copy.done`) call `dma_return` after the channel has let go of it (its
interrupt off and acknowledged, no transfer left, not busy) and before
the program gets it back. The Cortex-M0+ and M33 have no data cache:
both hooks are empty on the RP2040 and the RP2350 and cost nothing (no
function of theirs in `uart_tx.expected`'s image). A part with one (a
Cortex-M7) cleans the buffer's lines at the handoff (and invalidates them
when the DMA writes it) and invalidates them at the return: the H7's
stale-cache corruption cannot happen, since no code can reach the buffer
between the two calls. `test/dma/hooks.sh` replaces the RP2 parts' hooks
with recording ones and checks, for a transfer and for a copy, the
calls, their order, the address and length, and the channels' state at
each.

## 6. What a part's manifest gives

| name | RP2040 | RP2350 |
|---|---|---|
| `DMA_CHANNELS: u8` | 12 | 16 |
| `DMA_COUNT_MAX: u32` | 0xFFFFFFFF | 0x0FFFFFFF (`TRANS_COUNT`'s 28 bits, mode 0) |
| `DMA0` … : `DmaChannel<k>` | 12 | 16 |
| `DREQ_UART0_TX`, `DREQ_UART0_RX` | 20, 21 | 28, 29 |
| `DREQ_PIO0`, `DREQ_PIO1` | 0, 8 | 0, 8 |
| `UART0_DR_ADDR`, `PIO0_BASE`, `PIO1_BASE` | 0x40034000, 0x50200000, 0x50300000 | 0x40070000, 0x50200000, 0x50300000 |
| `dma_ctrl(size, incr_read, incr_write, treq, chain) -> u32` | `CTRL` with the RP2040's field places | the RP2350's (`INCR_WRITE` 6, `CHAIN_TO` 16:13, `TREQ_SEL` 22:17) |
| `dma_go<n>(read, write, count, ctrl)`, `dma_busy<n>()`, `dma_left<n>()` | channel n's registers by name | the same |
| `dma_handoff`, `dma_return` | empty | empty |

The per-channel hooks exist because Gyr has no address arithmetic and
the shared HAL cannot name `DMA_CH12_…` on a part that has 12 channels;
`n` is a value generic, so each instance is one channel's stores. The
block's `INTR`, `INTE0`, `INTS0`, `CHAN_ABORT` and `NVIC_ISER.dma_irq_0`
have the same names on both parts and are used by the shared file. The
simulator's DMA block and the PL011s' DREQ numbers are block parameters
(docs/sim_rp2.md §13).

## 7. A part without DMA: `REQUIRES`

A module of the standard library that exists only where the part has a
capability states it at its top level, `pub const REQUIRES: Str =
"dma"` (a flag of `hal.device.Caps`). `hal.dma` and `hal.dma.mem` keep
their code in their `.arm.gyr` files and give every other family a file
that holds nothing but the constant. Before names are resolved, the front
end (`modules_require`, `src/modreq.c`, called by `front_end`) reads each
loaded module's `REQUIRES` and the part's `CAPS` from its manifest's tree
(as it reads `EXEC`); a flag the part lacks is one error at the module's
`use`, and nothing is resolved, so there is no cascade of undefined names:

```
err_caps.gyr:4:9: error: hal.dma cannot be used on the atmega328p: it needs dma, and the atmega328p does not have dma (its CAPS, docs/manifest.md §17)
```

Without a device nothing is checked.

## 8. Cancellation

`Transfer`, `Copy`, `DmaBuf` and `Channel` are generic affine structs,
which the async lowering closes with a generic closer (docs/async.md §7:
the instance of `close<T, n>` whose parameter is the value's type).
`Transfer<T, n>` has one, `close`, which is `abort()`: so a cancellation
that drops a running transfer — a `select` arm or `with_timeout`
abandoning `t.done()`, which holds it, or a task cancelled while it holds
one — stops the channel (`CHAN_ABORT`, then until it is no longer busy)
before anything else runs: the channel never writes the buffer after the
cancellation. The glue discards what the closer gives back, so the buffer
and the channel stay claimed and are never used again; a program that
wants them back waits on a borrow instead and keeps the transfer:

```
var t = ch.start(buf, rx.rx_dma())
match await with_timeout(5.ms(), t.wait()) { Ok(_) => …, Err(_) => … }
let (buf, ch, moved) = t.abort()          // or await t.done()
```

(`timeout.gyr`: five bytes of eight come; `abort` gives them back.)
`cancel.gyr` is the other form, `with_timeout(5.ms(), t.done())`: five
bytes come, the timeout cancels the wait, the glue aborts the transfer,
and three bytes sent after it are not moved (`DMA ch1 5 transfers`). A
`DmaBuf` or a `Channel` held at a cancelled point still has no closer
(what would it give back to?) and is refused as before (docs/async.md §7).

## 9. Tests and sizes

`test/dma/` (golden cases) and `test/dma/run.sh` (`dma` in
test/run.sh), every program on the RP2040 and the RP2350:

- `uart_tx.gyr` — the Done test: 78 bytes to UART0 by DMA0 from `async fn
  main`. Its golden is `gyr size` on the RP2350: **1000 bytes of
  flash** (1116 before the Thumb backend's clean-up, docs/thumb.md §6.13;
  1464 before pass inline took the buffer and the target apart,
  docs/passes.md §9); `uart_tx.run.sim` decodes the text at 115200 baud. run.sh,
  over the VCD, on both parts and both executors: core 0 asleep from
  within 10 µs of the first start bit until DMA_IRQ_0, the run's only
  exception, wakes it 44.997 frames later (the 78th byte enters the TX
  FIFO 45 frames after the first, the FIFO and the transmitter having
  taken 33 at once): asleep 3.900 ms ≥ 45 × 10 bit periods − 20 µs;
- `uart_rx.gyr` (eight bytes received by DMA1, then sent back by DMA0),
  `timeout.gyr` (§8), `copy.gyr` (`hal.dma.mem`), `trait.gyr` (a driver
  generic over `D: Dma`), each with its `.run.sim`;
- `ws2812.gyr`: test/program/pio's WS2812 program fed sixteen words by
  DMA0 through `strip.tx.dma_to()`: GPIO16's timeline edge for edge
  within 8 ns of `ws2812_spin.gyr`'s, the 384 bits with no gap, the core
  asleep meanwhile; its golden is `gyr size` (1584 bytes on the RP2040 since the Thumb
  backend's size work, docs/thumb.md §6.13; 1976 when it was written,
  micro executor);
- `model/regs.gyr` under gyr test, the register level (docs/sim_rp2.md
  §13): an unpaced copy, `CHAIN_TO`, an abort of a timer-paced channel,
  the trigger aliases, interrupts (a null trigger, `IRQ_QUIET`, `INTF0`),
  `MULTI_CHAN_TRIGGER` and `N_CHANNELS`, halfwords with `BSWAP` and bytes
  into a write ring; `model/err_*.gyr`, what the model refuses;
- `cancel.gyr` and `cancel.run.sim` (§8: a transfer aborted by the glue);
- the errors: `err_use.gyr` (the buffer during the transfer),
  `err_channel.gyr` (a channel claimed twice), `err_static.gyr` (a static
  claimed twice and named after its claim), `err_drop.gyr`, `err_caps.gyr`
  (the ATmega328P), `err_count.gyr` (a
  made-up part with `DMA_COUNT_MAX` 4);
- sizes (flash): `ws2812.gyr` 1976 bytes on the RP2040 and 1772 on the
  RP2350 on the micro executor (2048 and 1840 on the full one), against
  1744 and 1576 for `ws2812_async.gyr`'s sixteen awaited pushes (1760 and
  1596 on the full one): the transfer costs about 200 bytes, the
  channel's start, the `done` future and `DMA_IRQ_0`'s handler. Pass
  inline takes the buffer (a slice), the target (an enum without
  payloads) and the transfer (a channel of no bytes) apart into registers
  (docs/passes.md §9), so the slice's length and `dma_ctrl`'s control word
  are constants; before it did, they lived in frame slots and the word
  was computed at run time: 2340 and 2124 bytes (2416 and 2200);
- run.sh also profiles `uart_tx.gyr` (`gyr sim --profile`: within `gyr
  stack`'s bound, every function's cycles as `gyr timing` computes),
  runs `uart_rx.gyr` built with `--debug` with the write hook silent and
  again with a side table marking its buffer freed (the DMA's writes are
  hits, docs/sim_rp2.md §13), and `hooks.sh` (§5).

## 10. Errors

| error | at |
|---|---|
| `'x' is used after it moved into 't', which holds it now; it is not there to use until 't' gives it back` | the use (§1) |
| `static 'S' already claimed by `b``, `static 'S' is claimed by `b`, so nothing else may use it: reach it through `b`` | the claim, the use (§1) |
| `'f' claims the static it is given: write &mut NAME of a static var, …` | the argument |
| `static 'S' has N elements, more than the M transfers one DMA channel makes (DMA_COUNT_MAX)` | the claim |
| `DMAn already claimed by `x``, `the DMA channel given to 'f' must be a constant, …` | the argument (§3) |
| `M cannot be used on the P: it needs C, and the P does not have C (its CAPS, …)` | the `use` (§7) |
| `'dma_to' gives a hal.traits.DmaTarget, and no hal.traits with one is loaded` | the method |
| `cancelling … would drop 't' of affine type Transfer<…>, …` | the program's future that may be cancelled (`t.done()` in a `with_timeout`), a note at the point in hal.dma (§8) |

## 11. Not done

- The second interrupt line (`DMA_IRQ_1`, and the RP2350's 2 and 3) is
  not used by `hal.dma`; the model has them.
- Chained control blocks, rings, byte swapping and the pacing timers have
  no `hal.dma` API (the model has them: `model/regs.gyr`).
- UART1, SPI, I2C, the ADC and PWM hand out no `DmaTarget` yet; the cpu
  engine of `program` has no `dma_to` (a program on it is refused with
  the engine named, docs/program.md §14.4).
- The error message of §8 is at the library's point, not at the
  `with_timeout` that abandons `done()`.
