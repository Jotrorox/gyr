# The PIO in the simulator — the specification of `src/sim_pio.c`

This file is the spec of the RP2040's programmable I/O blocks on the
Cortex-M simulator (Phase 2, task 41): one block's four state machines,
its instruction memory, FIFOs, IRQ flags and pad latches, cycle by cycle,
behind the block's registers. It is what makes `mote sim --vcd` a logic
analyser for `program` bodies: the pins a program drives are in the VCD
beside the core's, edge by edge at the clk_sys cycle they change. The
core, the bus and the peripheral interface are docs/sim_cm.md's, the
other RP2040 models and the machine from the manifest docs/sim_rp2.md's.
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit. Source: the RP2040 datasheet
(build-date 2024-07), chapter 3 (§3.4 the instructions, §3.5 the
functional details, §3.7 the registers). Where this file picks a reading
the datasheet leaves open, it says so; a measurement on a Pico wins over it.

| file | what |
|---|---|
| `src/sim_pio.h` | the engine's state and calls, the DMA request interface |
| `src/sim_pio.c` | the engine (`pio_core_*`, `pio_disasm`) and the model `pio` (`cms_pio_ops`) |
| `src/sim_rp2.c` | the IO bank's functions 6 and 7 (§7) |
| `src/sim_cm.c` | exact model steps (§2, docs/sim_cm.md §8) |

Nothing in `src/` names a part: BLOCKS names the model `pio` for PIO0
and PIO1 with their `reset` bit, first interrupt `irq` and first DMA
request `dreq` (docs/manifest.md §16), and IO bank function 6 + n is the
manifest's n-th `pio` block.

## 1. Words

A **cycle** is a clk_sys cycle; a machine **ticks** on the cycles its clock
divider lets through (§6) and executes on a tick, or counts down a
delay. **Time** is the simulator's time base (docs/sim_cm.md §1), the
machine's clock; once the startup runs clk_sys at 125 MHz from PLL_SYS on
the RP2040, a cycle is a cycle of time.

## 2. The two layers, and exact steps

**The engine** (`struct pio_core`) knows no time and no bus:
`pio_core_cycle(c, mask, in)` runs one cycle of the machines in `mask`
seeing GPIO inputs `in`, and returns what changed (pins, IRQ flags,
FIFOs). Within a cycle every machine reads the state the cycle started
with (the flags, the inputs) and the writes to shared state (the pad
latches, the flags) are applied together at its end, in the order of §5:
a flag one machine raises is seen by another on the next cycle, as in a
synchronous design. `test_sim_pio` drives the engine directly (§10).

**The model** (`cms_pio_ops`, kind `pio`) puts the engine behind the
block's registers. It is an **exact** model (`cms_exact`, docs/sim_cm.md
§8): while a machine is enabled, the simulator advances it to each of
its events at that event's time — between the cores' steps, and inside
an instruction that spans one (a 3-cycle APB store, an exception entry).
Its pins change at those times: a WS2812 edge lands on its own clk_sys
cycle, not at the next instruction boundary. The pins the running
instruction drove itself (a store to the SIO) are held back meanwhile and
appear at the instruction's end as always (docs/sim_cm.md §7), so both
are exact in one VCD (`mixed.sim`). With no machine enabled the block
turns exact off and is not advanced at all: CPU-only runs cost what they
cost before (a 2-instruction loop measured within noise).

The model's `next` is the time of the earliest tick at which an enabled
machine executes: a delay of N is one event N + 1 ticks on, not N + 1
events; a machine stalled on something only an event can change (an
empty FIFO, a flag, a pin) sleeps until one of: a register access of the
block (the core's or a DMA's), a flag change, an input change (§5). After
an input change, stalled machines retry every tick for the synchroniser's
two cycles plus one, so they see it when the datasheet's hardware would.

## 3. A state machine

State: X, Y, the ISR and OSR with their shift counts (0..32), the PC, the
delay left, the instruction being retried after a stall, a pending
EXEC'd or forced instruction, the IRQ wait, a TX and an RX FIFO, the
last sticky pin writes; configuration: `CLKDIV`, `EXECCTRL`, `SHIFTCTRL`,
`PINCTRL` (reset values `0x00010000`, `0x0001f000`, `0x000c0000`,
`0x14000000`). The power-on state is SM_RESTART's below with X, Y, the
OSR's contents and the PC 0.

**SM_RESTART** (CTRL bits 7:4) clears the shift counters, the ISR, the
delay, the IRQ wait, a stalled EXEC'd or forced instruction and the
sticky writes; X, Y, the OSR's contents, the PC and the FIFOs are kept.
The datasheet says the output shift counter is "cleared"; the model sets
it to **32, an empty OSR**, so the first OUT with autopull pulls. That
is the reading pico-sdk's WS2812 driver depends on (it restarts the
machine and its first pixel is right); a count of 0 would shift out the
32 zeros of a never-loaded OSR first.

**After an instruction**: the PC moves to the next one, from `WRAP_TOP`
to `WRAP_BOTTOM` (else + 1, modulo 32), unless it jumped (JMP taken, OUT
PC, MOV PC, any of them EXEC'd) or it was an EXEC'd or forced one (those
do not move the PC). Then its delay runs: the delay field's bits not used
by side-set, that many idle ticks.

## 4. The instructions

Every form of §3.4 with its encoding; a word or configuration the
datasheet reserves is a **simulator error** naming the block, the machine,
the word and the reason (`err_reserved.sim`), not a guess.

| | |
|---|---|
| JMP | conditions always, `!X`, `X--`, `!Y`, `Y--`, `X!=Y`, `PIN` (the GPIO `EXECCTRL.JMP_PIN` names, absolute), `!OSRE` (OSR count below `PULL_THRESH`); `X--`/`Y--` test the value before and decrement either way |
| WAIT | `GPIO n` (absolute), `PIN n` (`IN_BASE + n`, modulo 32), `IRQ n` (the rel form: `(n & 4) \| ((n + machine) & 3)`); stalls until the source equals the polarity; WAIT 1 IRQ clears the flag in the cycle it is met. Source 3, an index with bit 3: reserved |
| IN | sources PINS (the inputs rotated right by `IN_BASE`), X, Y, NULL, ISR, OSR; 4 and 5 reserved; count 0 is 32; shifts the source's low bits into the ISR (`IN_SHIFTDIR` 1: in at the top), the count saturating at 32. With autopush, when the count would reach `PUSH_THRESH` and the RX FIFO is full the IN stalls **before** shifting (RXSTALL); else it shifts and pushes, clearing the ISR and its count |
| OUT | destinations PINS and PINDIRS (the `OUT_BASE`/`OUT_COUNT` pins, the data's bits above the count 0), X, Y, NULL, PC, ISR (its count becomes the bit count), EXEC; shifts the OSR's low bits out (right) or its high bits (left), the count saturating. Autopull is the datasheet's pseudocode: with the OSR empty (count ≥ `PULL_THRESH`) the OUT refills from a non-empty TX FIFO and stalls for that cycle, or stalls on an empty one (TXSTALL); an OUT that empties it refills it at once if a word is there. `INLINE_OUT_EN`: data bit `OUT_EN_SEL` enables an OUT PINS/PINDIRS write; 0 skips it and ends a sticky write |
| PUSH | `IfFull` (nothing below `PUSH_THRESH`), `Block` (stall on a full RX FIFO, RXSTALL); a non-blocking PUSH to a full FIFO drops the word and sets RXSTALL; the ISR and its count are cleared. Bits 4:0 not 0: reserved |
| PULL | `IfEmpty` (nothing below `PULL_THRESH`), `Block` (stall on an empty TX FIFO, TXSTALL); non-blocking on an empty FIFO copies X; with autopull, a PULL of a full OSR (count 0) does nothing |
| MOV | destinations PINS (OUT mapping), X, Y, EXEC, PC, ISR (count 0), OSR (count 0, full); sources PINS (IN mapping), X, Y, NULL, STATUS (all ones while the FIFO `STATUS_SEL` picks holds fewer than `STATUS_N` words), ISR, OSR; operations none, invert, bit-reverse. Destination 3, source 4, operation 3: reserved. `mov y, y` is NOP |
| IRQ | set, clear (Wait then does nothing), wait (raise, then stall until the flag drops), the rel form as WAIT's; bit 7 or index bit 3: reserved |
| SET | PINS and PINDIRS (`SET_BASE`/`SET_COUNT` pins, at most 5), X, Y (the 5 bits, the rest cleared); others reserved |

**Side-set** (§3.5.1): `PINCTRL.SIDESET_COUNT` (0..5; more is a
reserved configuration) bits at the top of the delay field, the first the
enable when `EXECCTRL.SIDE_EN`; the remaining bits are the pins from
`SIDESET_BASE` (modulo 32), or their directions with `SIDE_PINDIR`. It
is applied on the instruction's **first** cycle, whether it stalls or not
— the WS2812 program's `out x, 1 side 0` drives the line low and holds
it there while the FIFO is empty — and not again on the retries.

**Delay** (§3.5.2): after the instruction completes, a stall's retries
included; 0..31 with no side-set. OUT EXEC and MOV EXEC ignore their own
delay; the EXEC'd instruction runs on the next tick and has its own.

**Forced instructions** (`SMx_INSTR`, §3.5.5): on a disabled machine the
word executes at once, at the store (pico-sdk sets pin directions and the
start address this way); on an enabled one it runs on the next tick
instead of the instruction at the PC, cancelling a delay or a stall in
progress (the model's choice: the datasheet says "immediately"). A forced
or EXEC'd instruction that stalls stays pending (`EXECCTRL.EXEC_STALLED`)
and is retried; SM_RESTART drops it.

## 5. Pins

The block keeps one output latch and one direction latch for 32 GPIOs
(`DBG_PADOUT`, `DBG_PADOE`). In a cycle each machine's writes are
applied in machine order, so the **higher machine wins** a pin both
write; within a machine its side-set wins over its OUT, SET or MOV. A
machine with `OUT_STICKY` re-asserts its last OUT/SET write in every
cycle in which the block runs while it is enabled (it matters only against
another machine's writes). Every pin range wraps modulo 32.

**Inputs** come from the IO bank as every peripheral's do (each pin's
level, its pad's pull when nothing drives it, input enable, `INOVER`;
docs/sim_rp2.md §5), whatever function the pin has. Each passes the
**two-flop synchroniser**: in cycle c a machine sees the level from before
cycle c − 2, unless its bit in `INPUT_SYNC_BYPASS` is set (then the level
from before cycle c). A machine reading a pin its own block drives sees
its write one cycle later bypassed, three synchronised. The model keeps
the last 32 input changes for this (`PIO_HIST`); a change of a pad's or
`INOVER` configuration counts from the store that made it.

## 6. The clock divider

`CLKDIV` is INT.FRAC (16.8; INT 0 is 65536). Machine n ticks on cycle
`c0 + floor(j × D / 256)` for j = 1, 2, … with D = INT × 256 + FRAC:
a first-order fractional divider, each period INT or INT + 1 cycles
(the model's phase: the datasheet does not give the dither's order). At
15.625 (8 MHz from 125 MHz, the WS2812 case) the ticks are 15, 31, 46,
62, 78, 93, 109, 125 cycles on, so a span of 3 ticks is 46 or 47 cycles
(368 or 376 ns, nominally 375), 7 ticks 109 or 110 (872 or 880 ns), 10
ticks 156 or 157 (1248 or 1256 ns): **every edge within one clk_sys
cycle (8 ns) of its nominal time**, which is the tolerance `timing.sh`
asserts.

The divider runs whether the machine is enabled or not (§3.5.5: "free
running"); enabling a machine starts it on the divider's next tick, its
delay where it left off. `CLKDIV_RESTART` (CTRL bits 11:8) puts c0 at the
current cycle, so machines restarted in one write tick in lockstep
(`restart.sim`). A write to `CLKDIV` keeps the phase: c0 moves to the
last tick and the new divisor counts from there.

The divider counts clk_sys, the core clock CLOCKS gives (docs/sim_rp2.md
§4): when it changes, the block rebases its cycle count at the time it
last ran, so the cycles from there count at the new rate. While no
machine is enabled the block does not run, so a clock change then counts
from the last time it did; it changes only the free-running phase, which
`CLKDIV_RESTART` resets (every pico-sdk program start restarts it).

## 7. The IO bank, reset and interrupts

A PIO's pins reach a pad only where `IO_BANKn_GPIOk_CTRL.FUNCSEL` is 6
(PIO0) or 7 (PIO1) — the manifest's first and second `pio` block — and
then through `OUTOVER`, `OEOVER` and the pad's `OD` like any function
(docs/sim_rp2.md §5); elsewhere the PIO's latches drive nothing
(`gate.sim`). A block held in reset (its `RESETS_RESET` bit) drives no pin
and an access to it is the common simulator error; setting the bit resets
it to the power-on state.

`INTR`: `SMn_RXNEMPTY` (bits 3:0), `SMn_TXNFULL` (7:4), flags 0..3 (11:8);
flags 4..7 are the block's own. `IRQ0_INTS` = (`INTR` | `IRQ0_INTF`) &
`IRQ0_INTE`, likewise IRQ1; line `irq` (PIO0_IRQ_0, interrupt 7 on the
RP2040) is high while `IRQ0_INTS` is not 0, `irq` + 1 while `IRQ1_INTS`
is, level-sensitive on both cores' NVICs (`nvic.sim`). The flags change
by IRQ and WAIT instructions, a write of 1 to `IRQ` (clear) or
`IRQ_FORCE` (set); when a machine raises a flag another clears in the
same cycle, the raise wins.

## 8. The FIFOs and the DMA request lines

Each machine has a TX FIFO (system → machine) and an RX FIFO of 4 words.
`SHIFTCTRL.FJOIN_TX` makes the TX FIFO 8 deep and leaves no RX FIFO
(always full and empty), `FJOIN_RX` the other way; changing either
flushes both (`join.sim`). The system writes `TXFn` (to a full FIFO: the
word is dropped, `FDEBUG.TXOVER`) and reads `RXFn` (from an empty one: 0
and `FDEBUG.RXUNDER`; the datasheet calls the value undefined). `FSTAT`
(RXFULL, RXEMPTY, TXFULL, TXEMPTY), `FLEVEL` (4 bits per FIFO), `FDEBUG`
(RXSTALL, RXUNDER, TXOVER, TXSTALL; write 1 to clear).

**DMA request lines**, the interface task 37's DMA model uses: the TX
line of machine n is high while its TX FIFO is not full, the RX line
while its RX FIFO is not empty (a missing FIFO: both low). The block's
`dreq` parameter is the DREQ number of TX0; TX1..3 follow, then RX0..3
(on the RP2040's manifest: PIO0 0..7, PIO1 8..15, as the datasheet's
DREQ table). From `sim_pio.h`:

- `cms_pio_dreq(pio)`: the eight lines now (bit n TXn, bit 4 + n RXn);
- `cms_pio_on_dreq(pio, fn, ctx)`: `fn(ctx, dreq, level)` is called at
  `cms_now()` whenever a line changes — a machine's pull or push at its
  tick, a system access at the access — and for every line at the block's
  reset. One subscriber per block.

The DMA moves words through the block's `read` and `write` hooks at
`TXFn`/`RXFn` exactly as the core's loads and stores do (byte and
halfword writes replicated, §9), so the FIFO, FDEBUG and wake-up rules
above hold for it unchanged.

## 9. The registers

The block's 16 KB: the registers at +0x000 and the atomic xor, set and
clear aliases at +0x1000, +0x2000, +0x3000 (docs/sim_rp2.md §2; for a
write-1-to-act register the bits written as 1 act through the normal, xor
and set windows, none through clear). A byte or halfword store is
replicated across the word, a narrow load takes its lane.

| offset | register | |
|---|---|---|
| 0x000 | `CTRL` | `SM_ENABLE` rw; `SM_RESTART`, `CLKDIV_RESTART` act on 1 and read 0 |
| 0x004 0x008 0x00c | `FSTAT`, `FDEBUG`, `FLEVEL` | §8 |
| 0x010..0x01c | `TXF0..3` | write only: a load is a simulator error |
| 0x020..0x02c | `RXF0..3` | read only (stores ignored) |
| 0x030 0x034 | `IRQ`, `IRQ_FORCE` | the flags: write 1 to clear / to set (`IRQ_FORCE` write only) |
| 0x038 | `INPUT_SYNC_BYPASS` | §5 |
| 0x03c 0x040 | `DBG_PADOUT`, `DBG_PADOE` | the latches (read only) |
| 0x044 | `DBG_CFGINFO` | `0x00200404`: 32 instructions, 4 machines, FIFOs of 4 |
| 0x048..0x0c4 | `INSTR_MEM0..31` | write only (16 bits) |
| 0x0c8 + 0x18 n | `SMn_CLKDIV`, `_EXECCTRL`, `_SHIFTCTRL`, `_ADDR`, `_INSTR`, `_PINCTRL` | `EXEC_STALLED` and `ADDR` read only; `INSTR` reads `INSTR_MEM[PC]`, a write is a forced instruction (§4) |
| 0x128 | `INTR` | §7 (read only) |
| 0x12c..0x140 | `IRQ0_INTE`, `_INTF`, `_INTS`, `IRQ1_*` | §7 (`INTS` read only) |

Any other offset is a simulator error naming it. The trace names the
registers (`reg_name`).

**The report** gets one line per block a program enabled a machine of,
listing the machines that executed: `PIO0      sm0 194 instructions, pc
0 (stalled); sm1 …` (`(disabled)` for one no longer enabled).

## 10. Tests

- `test/sim/pio/pio.txt`, run by `test/unit/test_sim_pio.c`: 137
  single-instruction tests of the engine — every instruction and operand
  form of §4, side-set (plain, optional, pindirs, wrapping, beating SET),
  delay (31, after a stall), autopush and autopull with their stalls,
  FIFO joins, STATUS, EXEC and forced words, the rel IRQ forms, machine
  priority, `OUT_STICKY`, `INLINE_OUT_EN`, the reserved encodings — each
  state worked out by hand from the datasheet, and each word's pioasm
  text checked against `pio_disasm`. The format is in the file's header.
- `.sim` cases on the RP2040's manifest, the programs beside them
  (`*.s`, assembled by `assemble.sh` with `pio.inc` and test/sim/rp2's
  `rp2.inc`; the `.hex` committed), loading PIO programs through the
  registers as pico-sdk does: `ws2812.sim` and `ws2812_sdk.sim` (below),
  `irq.sim` (two machines in an IRQ handshake, stalling on a full RX FIFO
  and going on when the core reads it), `rx.sim` (a clocked receiver
  with autopush, the script driving the pins, the core polling FSTAT),
  `join.sim` (§8), `nvic.sim` (both interrupt lines through the NVIC),
  `restart.sim` (`CLKDIV_RESTART` lockstep, `SM_RESTART`), `gate.sim`
  (§7), `mixed.sim` (§2), `err_reserved.sim`, `err_wo.sim`.
- `test/sim/pio/timing.sh` (run by `test/run.sh`) runs the WS2812 and
  mixed cases with `--vcd` and checks the VCD with awk: for the WS2812
  cases two words decoding to `0xa5c30f`, `0x5a3c96`, every high within
  8 ns of nominal, every bit period within 8 ns of 1250 ns, the line low
  for ≥ 40 us between the words and at the end; for `mixed.sim` every PIO
  edge exactly 56 ns after the last and every core edge 48 ns.

**The WS2812 programs.** The plan's case is "the lowered WS2812 program
drives the modelled pin with 375/875 ns highs at 8 MHz and 10 cycles per
bit". `ws2812.s` carries two programs by hand. Program 0 is the concept's
WS2812 body (the language concept, "Programmable state machines": `let b
= tx.next()`, `data = 1`, `wait 2`, `data = b`, `wait 3`, `data = 0`, `wait
1`) lowered to four words with one optional side-set bit: `out x, 1 side
0` (0x7021), `nop side 1 [2]` (0xba42), `mov pins, x [3]` (0xa301), `nop
side 0 [1]` (0xb142); its highs are 3 and 7 cycles, **375 and 875 ns**
(measured 368..376 and 872..880 ns, periods 1248..1256 ns). Program 1 is
pico-sdk's `ws2812.pio` (T1 = 2, T2 = 5, T3 = 3: 0x6221, 0x1123, 0x1400,
0xa442), whose highs are T1 = 2 and T1 + T2 = 7 cycles: **250 and 875 ns**
at the same clock (measured 248..256, 872..880). The two do not agree on
the 0-bit's high, so task 39's two statements — "the WS2812 body lowers
to the words of pico-sdk's ws2812.pio" and the concept's "T0H = 375 ns" —
cannot both hold; docs/program.md §13 records how task 39 split them. Its
engine lowers the concept's body to 0x6021, 0xa20b, 0xa301, 0xa103 (the
same timeline as program 0, `MOV PINS, NULL|~NULL` for side-set), and
`timing.sh` checks the run of a Mote program that loads it
(`test/program/pio/ws2812_load.mt`) as it checks these two.
Both cases show the FIFO-empty stall: 51 us low between the words.

## 11. Limits and what is not modelled

`PIO_HIST` (32) input changes for the synchroniser; the FIFOs are
`PIO_FIFO` (4) deep, 8 joined. Each machine's PC is not a VCD signal: the
timeline's signals are one bit (docs/sim.md §9.6) and a 5-bit value would
need a new variable kind in the shared VCD writer; the report gives the
PC at the end and `SMn_ADDR` reads it. The RP2350's PIO v1 (a block
with `layout 2`, task 27): its three blocks are three models; the
interrupt registers 0x44 higher (`INTR` 0x170 …), `GPIOBASE` at 0x168
(0 only: a base of 16 is refused), `DBG_CFGINFO` with the version 1 in
bits [31:28]; the registers at 0x128..0x164 (the RX FIFOs' direct access)
are a simulator error, and the v1 instructions (`MOV` to and from the RX
FIFO, `IRQ PREV/NEXT`, `WAIT JMPPIN`) are not modelled. The synchroniser
of the PIO's own pad outputs is not separate from the input's; clock
dividers glitch-free across a `CLKDIV` write mid-period (the phase rule
of §6 instead).
