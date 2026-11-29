# Device manifests — the specification of `src/manifest.c`

This file is the spec of registers and device manifests (Phase 1, task 10).
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

A device manifest is Gyr source: the module `hal.devices.NAME` in the
standard library (`std/hal/devices/NAME/`). It states a part's facts as
constants whose types come from `hal.device` (`std/hal/device/`), and it
declares the part's registers with `reg`. Adding a part is writing a
manifest; nothing in `src/` changes. `std/hal/devices/atmega328p` was
written after `attiny85` to check exactly that.

## 1. Who does what

| stage | what it does with a manifest |
|---|---|
| parser | parses `reg` items; expands field ranges (`pb0..pb5`) |
| type checker | turns each `reg` into a field table (`struct reg_info` on its decl): bit position, width and access of every field; checks every register read and write in every function body against it (§3) |
| comptime | evaluates the constants (`DEVICE`, `VECTORS`, `INTERRUPTS`, the pins) and every register's address |
| manifest pass | runs after comptime; reads those values into `struct manifest` (`p->manifest`), checks that they agree (§5), checks `#[isr]` vectors and `#[claim]` pins over the whole program (§6, §7) |
| call graph | runs after it, device or not: what an `#[isr]` may call and touch (docs/calls.md §2) |

The access rules need no evaluation, so the type checker enforces them
straight from the declaration. Everything with a number in it (addresses,
memory sizes, which instructions reach a register) goes through comptime,
so a manifest may compute it (`@IO + 0x18`).

The device is `hal.devices.NAME` when `gyr check --target NAME` is given
(it is loaded even if no file imports it), else the one loaded module
that declares `DEVICE` with type `hal.device.Device`. Two device
manifests in one program are an error. Without a device, registers and
claims are still checked; vectors are not.

`gyr check --manifest` prints the device table.

**The device prelude.** When exactly one device module is loaded, its
public items are in scope in every module, after everything else: a name
that no local, import, item of the module or built-in defines resolves
to the device's item of that name (`resolve.c`, `lookup`). So doc.pdf's
blink can say `gpio.pin(PB0)` without importing `PB0`, and `hal.gpio`
writes `PINB`, `DDRB` and `PORTB` without naming a part (docs/avr.md
§14); a program that imports the names explicitly is unaffected. With no
device, or two, there is no prelude, and such a name is `'PB0' is not
defined`. Because the prelude comes after every other name, a name added
to a manifest can never change what a program means (doc.pdf: no glob
imports, "so adding a name to the standard library can never break a
program"): the program's own name of that spelling wins. In a pattern, a
lowercase name is a constant pattern only when the program sees the
constant itself (a local, an import, its module): the prelude's
lowercase names (`low`, `change`, `pullup`, §9) never turn `let low = …`
into a test.

## 2. Registers

```
pub reg PORTB @0x38 : bits(u8) { pb0..pb5: 1, _: 2 }
pub reg TIFR @0x58 : bits(u8) { _: 1, tov0: 1, tov1: 1, ... } access w1c
pub reg USISR @0x2E : bits(u8) { usicnt: 4, usidc: 1, ... } access { usidc: ro, usipf: w1c }
pub reg TCNT1 @0x84 : u16
pub reg USIBR @0x30 : u8 access ro
```

- **Address**: an expression of type `u32` evaluated by comptime (a
  32-bit address serves both families, before the target's `usize` is
  known). On AVR it is a data-space address, the I/O address plus 0x20, so
  one number serves `lds`/`sts`, `in`/`out` and `sbi`/`cbi` (the
  datasheet's "0x18 (0x38)" is written `@0x38`), and a register lies
  between the I/O base and the start of SRAM. On a Cortex-M part it is a
  bus address within `DEVICE.io` and outside every memory (§16). A
  register must not overlap another.
- **Type**: `bits(uN) { ... }` or a plain unsigned `uN` (`u8` to `u64`; the
  RP2040's are `u32`). Bit fields are
  listed **from bit 0 up**; `_` is reserved space. `pb0..pb5: 1` is six
  1-bit fields `pb0` … `pb5`. The names must differ only in a trailing
  number that counts up (a leading zero, `a00..a07`, keeps the width).
- **Access**: `rw` (the default), `ro`, `wo`, `w1c`, `w1t` or `w1s`. `access K`
  sets every field (or a register without fields); `access { f: K, ... }`
  sets single fields (ranges allowed); `access K { ... }` does both.

| kind | meaning |
|---|---|
| `rw` | read and write |
| `ro` | read-only; the hardware ignores writes |
| `wo` | write-only; reads as 0 (a strobe such as FOC0A, USITC) |
| `w1c` | a flag: writing 1 clears it, writing 0 does nothing |
| `w1t` | writing 1 toggles something (PINB toggles PORTB), 0 does nothing |
| `w1s` | writing 1 sets something, 0 does nothing; reads give the state (the NVIC's `ISER`). Unlike `rw` it is not kept by a field write's read-modify-write (§8), so a field write of a register of `w1s` fields stores only that field |

## 3. Register access rules

A register's name is a value of its type: `bits(uN) { ... }` reads as a
`uN` in arithmetic and comparisons, `as` converts it to an integer, and an
integer (or literal that fits) may be stored into it. `R.f` is a field,
typed as the register's base integer. In a body:

1. **Read** `R.f`: an error if `f` is `wo` or `_`. Read `R`: an error if
   every field is `wo` (or the register is `wo`).
2. **Write** `R.f = v`: an error if `f` is `ro` or `_`; an error if every
   field of `R` is `wo` and there are several, since the others cannot be
   read back. Write `R = v`: an error if every field is `ro`.
3. **Constants fit**: in `R.f = c` with a constant `c`, `c` must fit `f`'s
   width; in `R = c`, `c` must leave every `_` bit 0.
4. **Read-modify-write**: `x op= v` reads `x` and writes it. For a `w1c`
   or `w1t` field, or a whole register holding one, writing back what was
   read clears (toggles) every such bit that is set. So it is an error to
   - compound-assign such a field or register, or
   - assign it a value that reads it back: `R = R & m` for the register,
     `R.f = R.f` or `R.f = R` for the field — directly or through locals:
     a local assigned anything read from `R` (`let t = R`, or computed
     from such a local) holds `R`'s value, so `R = t` is the same
     read-modify-write. This is tracked over the whole function, not
     path by path: a local that ever holds a value read from `R` counts.

   `R.f = v` on an `rw` field of a register that also holds flags is
   fine: the backend writes 0 to every bit that is not `rw` (§8).
5. **No references**: `&R`, `&mut R`, `&R.f` are errors. Registers are
   read and written directly.

A register read in a constant is a comptime error: it has no
compile-time value.

## 4. Device facts

`hal.device` declares the types; the manifest declares:

| constant | type | holds |
|---|---|---|
| `DEVICE` | `Device` | name, `arch` (`Arch.Avr25`, `Arch.Avr5`, `Arch.ArmV6m` §16), `osc` (internal oscillator), `clock` (system clock with factory fuses; gyr.toml may configure another, §13), `signature`, `flash`/`sram`/`eeprom` (`Memory { start, size, page }`), `io` (`Io { base, bit_end, end }`), `reserved` |
| `VECTORS` | `[Str; N]` | the interrupt vectors by number; vector 0 is the reset |
| `INTERRUPTS` | `[ExtInt; N]` | each pin interrupt: `vector`, `sense` (`Sense { low, change, falling, rising }`) and `pins`, in the order of their mask bits |
| one per pin | `Pin` | `Pin { port: b'B', bit: 0 }` |
| `SLEEP` | `[Sleep; N]` | each sleep mode, by the name of its `Mode` variant, and the wake sources that wake the part from it (`Sleep { mode, wake_on }`, §10) |
| `ENABLES` | `[Enable; N]` | for every vector but the reset, the field that turns its interrupt on (`Enable { vector, reg, field }`, §12) |

`io` is in data addresses: `sbi`/`cbi`/`sbis`/`sbic` reach
`[base, bit_end)`, `in`/`out` reach `[base, end)`, `lds`/`sts` reach
everything. A register is **sbi-reachable** when it is one byte inside the
first range; `struct mf_reg` records `bit` and `inout`.

`reserved` bytes at the top of SRAM belong to the runtime (the trap
reason and the boot record, docs/avr.md §7). The sense facts are what
`#[sense]` checks `pcint.enable(btn, edge = falling)` against (§9): a pin
change interrupt senses `change` only.

`hal.device` also declares the types of the names of §9: `enum Pull {
Floating, Up, Down }`, `enum Edge { Low, Change, Falling, Rising }` and
`struct Wake { vector: u8 }`. And the ATtiny85's manifest declares its
sleep modes, `pub enum Mode { Idle, AdcNoise, PowerDown }` in the order
of `MCUCR.sm` (doc.pdf: "Sleep modes are an enum from the manifest"), and
the general purpose I/O registers `GPIOR0..2` (`bits(u8) { b0..b7: 1 }`),
where the micro executor keeps its state (docs/exec.md §3).

## 5. Consistency checks

The manifest pass reports, at the declaration:

- I/O ranges that do not nest (`base <= bit_end <= end <= sram.start`), or
  `reserved` not smaller than SRAM;
- no `VECTORS`, or a vector listed twice;
- two pins with the same port and bit;
- an interrupt whose vector is not in `VECTORS`, that senses nothing,
  that is listed twice, or that lists a pin the device does not declare;
- a constant of type `Wake` not named after its vector (`PCINT0: Wake =
  Wake { vector: 3 }` where vector 3 is `WDT`), or naming vector 0;
- a `SLEEP` entry whose `mode` is no variant of `Mode` or is listed
  twice, a wake source that is no interrupt, and a variant of `Mode` that
  `SLEEP` does not list (`test/manifest/err_sleep.gyr`);
- an `ENABLES` entry whose vector is not in `VECTORS` or is the reset,
  whose register is not one of the device's own, or whose field that
  register does not have; and a vector but the reset that no entry
  names (§12, `test/manifest/err_enables.gyr`);
- a register outside the I/O memory, or overlapping another (reported at
  the one declared later, or at the program's when one of the two is the
  device's). This holds for every `reg` in the program, not only the
  manifest's: a driver or the program may declare registers too, and
  they join the device table (so the sbi-reachability query answers for
  them).

## 6. Interrupt vectors

With a device, the first argument of every `#[isr(...)]` must name one of
its vectors, not vector 0, and no vector has two handlers in one module.
A library's handler is bound only when the program uses the library
(docs/passes.md §2), so two handlers of one vector in different modules
are pass_reach's error, and only when both are bound. For the same
reason a standard-library handler of a vector the part does not have is
let through here (one module serves several parts: the PIO engine's
`irq2` handles the RP2350's `PIO2_IRQ_0`, which the RP2040 lacks) and is
an error only if pass_reach binds it (`'PIO2_IRQ_0' is not an interrupt
vector of rp2040; the program binds this handler by using module …`),
which nothing does on a part that lacks it.

## 7. Pin claims

`#[claim(p)]` on a function says that calling it claims the pin passed as
its parameter `p`, which must have type `hal.device.Pin`; `#[claim(a,
b)]` claims each pin it names, at most `CLAIM_MAX` = 4 (hal.usi's
`i2c(sda, scl)` claims both of its lines). At every call
the argument must be a constant naming a pin (directly, as `PB0`, or
through another constant, `const LED = PB0`), or the calling function's
own `#[claim]` parameter, which passes the caller's claim on and is not a
new one. Each pin is claimed at most once in the whole program; a second
claim is an error in doc.pdf's wording, `PB0 already claimed by `led``,
naming the binding whose initialiser holds the first claim (`PB0 already
claimed` when the first claim initialises no `let` or `var`), with a note
at the first claim (`PB0 is first claimed here`). Claims are counted per
call site, reachable or not (reachability is task 12). Every claim made is
kept on the manifest (`manifest.claims`: the pin, the argument's span,
the binding and the `#[claim]` function), for gyr lsp's hover over a pin
(docs/lsp.md §6).

**DMA channels and buffers** (task 37, docs/dma.md §1, §3) are claimed
the same way. A `#[claim]` parameter of type `hal.device.DmaChannel<n>`
takes a constant of the manifest (`DMA0` …), claimed once (`DMA3 already
claimed by `tx_ch``), kept on `manifest.claims` with port 0xFF and the
channel as its bit. A `#[claim]` parameter of a `&mut` type takes `&mut
NAME` of a `static var` (`'f' claims the static it is given: …`), each
static once (`static 'S' already claimed by `b``), longer than the
manifest's `DMA_COUNT_MAX` never (`static 'S' has N elements, more than
…`); and after the claims every other use of a claimed static's name
anywhere in the program is an error at the use (`static 'S' is claimed by
`b`, so nothing else may use it: reach it through `b``), with a note at
the claim. Tests: `test/dma/err_channel.gyr`, `err_static.gyr`,
`err_count.gyr`.

**Accelerator engines** (task 65, docs/accel.md §4): a `#[claim]`
parameter of type `hal.device.Engine` takes a constant of the manifest
(`SHA256`, `TRNG`, `SNIFFER`), claimed once, kept with port 0xFE and the
engine's `id` as its bit (`the engine SHA256 already claimed by `e``).
A claim made inside a module of hal.accel (an engine) that collides with
one of the program's is said at the program's, naming the engine (`DMA11
is claimed by hal.accel.rp2_sniffer, the engine an accelerated trait the
program uses resolved to …`), and an engine module that nothing calls
(docs/accel.md §2: no reference to an `#[accel]` function of its trait)
claims nothing. Tests: `test/accel/err_engine.gyr`, `err_channel.gyr`,
`ok_uncalled.gyr`.

hal.usi's master (a claiming call whose result is `hal.usi.I2c`) is
checked against the manifest's `USI` table (§14): its two pins must be
the USI's, SDA then SCL (`the USI's SDA is PB0 on the attiny85`), and a
part without a `USI` has none to give (`the atmega328p has no USI …`).
`test/manifest/err_claim_usi.gyr`, `err_claim_many.gyr`.

## 8. What later passes rely on

- `struct manifest` (manifest.h) is the only source of device facts after
  this pass; the queries are `manifest_reg`, `manifest_pin`,
  `manifest_vector`, `manifest_irq` and `manifest_senses`.
- A field write lowers to `field_rmw` (task 11) with the register's
  address, the field's mask and width (on a Cortex-M part the register may
  have atomic aliases, §16.1). The AVR backend uses `sbi`/`cbi` for a
  1-bit write to an sbi-reachable register; that is safe on registers
  holding flags only because these parts' `sbi`/`cbi` touch the one bit,
  which task 15 confirms against each datasheet before relying on it. Otherwise it reads, keeps only the `rw` bits, merges the
  field, and writes, so `wo`, `ro`, `w1c` and `w1t` bits other than the
  field are written as 0.

## 9. Names for the facts, and `#[sense]`

doc.pdf writes `gpio.pin(PB2).input(pullup)`, `pcint.enable(btn, edge =
falling)` and `power.sleep(Mode.PowerDown, wake_on = [PCINT0])` with no
import beyond `use hal.{gpio, pcint, power, timer}`: these are names a
manifest gives its facts, and the device prelude (§1) puts them in scope.
The ATtiny85's manifest declares

| name | type | what |
|---|---|---|
| `pullup` | `Pull` | what its inputs can be pulled to (`Pull.Up`; a part with pull-downs adds `pulldown`) |
| `low`, `change`, `falling`, `rising` | `Edge` | the senses its pin interrupts are asked for |
| `INT0`, `PCINT0`, `TIMER0_OVF`, `WDT` | `Wake` | its wake sources, after their vectors (`Wake { vector: N }`) |
| `Mode` | enum | its sleep modes |

(`#[isr(PCINT0)]` names a vector by its spelling; the attribute's
argument is no expression, so the constant `PCINT0` and the vector do not
meet.)

**`#[sense(param, VECTOR)]`** on a function says that its parameter
`param`, an `Edge`, asks the pin interrupt on `VECTOR` for that sense.
The manifest pass checks every call (and method call) of such a function
against the device's `INTERRUPTS`: the argument for `param` (or its
default) must be a constant — a constant such as `falling`, or a variant
`Edge.Falling` — and the interrupt must sense it. `hal.pcint.enable` and
`hal.gpio.edge` carry `#[sense(…, PCINT0)]`, so on the ATtiny85, whose
`PCINT0` senses `change` only:

```
pcint.enable(btn, edge = falling)
error: PCINT0 on the attiny85 cannot detect a falling edge; it senses change, so use pcint.enable(btn) and test the pin's level where the change is handled
```

— doc.pdf: "pcint.enable(btn, edge = falling) is a compile error there,
and pcint.enable(btn) plus a level test in the handler is what the error
suggests". The suggestion keeps the call's text and what it passes before
the edge (`btn.edge()` for the method). A sense that is not a constant is
an error naming the function and the vector.

## 10. Sleep modes and `#[wake]`

doc.pdf, "Power and clocks": "Sleep modes are an enum from the manifest;
power.sleep(Mode.PowerDown, wake_on = [PCINT0]) emits exactly the
register sequence for that part", and its manifest syntax gives each mode
its wake sources (`mode DeepSleep { …, wake_on [core.lp, lp_gpio,
lp_timer] }`); "Edge and level facts come from the manifest and are
checked", because "one wrong edge/level fact becomes a button that never
wakes the part". A manifest declares, beside `enum Mode`,

```
pub const SLEEP: [Sleep; 3] = [
    Sleep { mode: "Idle", wake_on: [INT0, PCINT0, TIMER1_COMPA, …, USI_OVF] },
    Sleep { mode: "AdcNoise", wake_on: [INT0, PCINT0, EE_RDY, ADC, WDT, USI_START] },
    Sleep { mode: "PowerDown", wake_on: [INT0, PCINT0, WDT, USI_START] },
]
```

after the datasheet's table of sleep modes (the ATtiny85's 7-1, the
ATmega328P's 10-1, whose six modes it lists the same way): idle keeps
every clock but the CPU's, so every interrupt wakes the part, and each
deeper mode keeps fewer. Each manifest names a `Wake` constant after
every interrupt vector (§9), so every source the table needs has a name.
INT0 wakes the part from the deeper modes on its low level only; the
table says that INT0 can wake it, and which sense it is set to is the
program's run-time choice, which this check does not see.

**`#[wake(mode, wake_on)]`** on a function says that its parameter
`mode` is a `Mode` and `wake_on` the list of `Wake` sources the call
counts on to wake from it. `hal.power.sleep` carries it. At every call
whose mode is a constant (`Mode.PowerDown`, or a constant of the enum)
and whose list is an array literal, each listed source that is a
constant must wake the part from that mode by `SLEEP`, or it is an error
at the source, naming the modes it does wake the part from:

```
power.sleep(Mode.PowerDown, wake_on = [TIMER0_OVF])
error: TIMER0_OVF does not wake the attiny85 from Mode.PowerDown, which only INT0, PCINT0, WDT and USI_START wake; sleep in Mode.Idle
```

A mode or a list computed at run time is not checked (Phase 1 checks
what is known at the call); a manifest without `SLEEP` checks nothing.
`gyr check --manifest` prints the table under `sleep`, one mode a line
with its wake sources, the names in a column as wide as the longest
(`ExtendedStandby` on the ATmega328P). The cases are `test/exec/err_wake.gyr` and
`err_wake_adc.gyr`.

## 11. The tick: `fn tick_start()`

doc.pdf gives the micro executor "u16 ticks from one 8-bit timer overflow
ISR" and each executor "one hardware timer … from the manifest". So the
one function a manifest declares is how its tick starts:

```
pub fn tick_start() {
    TCCR0B = 3                  // cs0: clock / 64
    TIMSK.toie0 = 1             // the ATmega328P: TIMSK0.toie0
}
```

`hal.timer.tick` (part-neutral: `TICK` is 256 × 64 cycles of
`DEVICE.clock`, its handler sets a bit of `GPIOR1`) leaves the starting to
whoever runs the waits: the micro executor writes the ATtiny85's
registers itself at reset (docs/exec.md §3), and `.block()` on a wait for
time, where no executor runs, calls the device's `tick_start()` (async
lowering finds it in the device module by name; docs/exec.md §3.3). A
neutral library cannot name `TIMSK`, which the ATmega328P calls
`TIMSK0`, so the part-specific step lives with the part's facts, and a
new part's manifest says how its tick starts without a change to the
library or the compiler. A manifest without it makes `.block()` on
`timer.after` an error naming the device, at the program's first such
`.block()`: `.block() on a wait for time needs the tick started, and the
manifest of NAME has no fn tick_start()` (test/exec/notick, whose project
carries an ATtiny85 manifest without it).

## 12. What enables each interrupt: `ENABLES`

doc.pdf: "The vector table is emitted by the compiler. Unused vectors
point at a one-instruction default handler, or at reset on parts where
every byte counts." The core jumps to vector `k` only when its interrupt
is enabled, by one field of a peripheral register (and `I`). A manifest
says which field, for every vector but the reset, after the datasheet:

```
pub const ENABLES: [Enable; 14] = [
    Enable { vector: "INT0", reg: "GIMSK", field: "int0" },
    Enable { vector: "PCINT0", reg: "GIMSK", field: "pcie" },
    Enable { vector: "TIMER0_OVF", reg: "TIMSK", field: "toie0" },
    …
    Enable { vector: "WDT", reg: "WDTCR", field: "wdie" },
]
```

(`hal.device.Enable { vector: Str, reg: Str, field: Str }`). The
register must be one of the device's own and have the field; every
vector but the reset must be named (§5). The ATtiny85's lists its 14
vectors; for the three peripherals Phase 1 has no driver for it declares
the registers that hold their enables, `EECR` (EE_RDY: `eerie`), `ACSR`
(ANA_COMP: `acie`) and `ADCSRA` (ADC: `adie`). The ATmega328P's lists
its 25, and declares `TIMSK2`, `EECR`, `ACSR`, `ADCSRA` and `SPMCSR` for
them. `gyr check --manifest` prints the table under `enables`, a vector
and its `REG.field` a line.

The backend reads it (docs/avr.md §4): a store of the program that may
set the enable of a vector the program does not bind is an error naming
the vector, and the vector table ends at the last bound vector only when
no unbound vector can be enabled. A manifest without `ENABLES` keeps the
full table and checks nothing.

## 13. The configured clock: `[target] device` and `clock`

doc.pdf, "Power and clocks": "F_CPU and everything derived from it (baud
divisors, delay loops, program timings) are comptime constants, so a clock
change is a build-time choice: [target] clock = "8MHz""; and gyr.toml's
keys `[target] device`, `clock` and the per-target override
`[target.attiny85] clock`. A manifest states the clock of a factory-fused
part (the ATtiny85: 1 MHz, CKDIV8 programmed); a board may run it at
another (the Digispark: the PLL, tuned by its bootloader to 16.5 MHz).

```toml
[target]
device = "attiny85"     # the part, as --target names it
clock = "16.5MHz"       # Hz, kHz or MHz; a decimal point is allowed

[target.attiny85]       # for this part only; wins over [target] clock
clock = "16.5MHz"
```

`[std] tick` reaches a manifest the same way (docs/exec.md §14.4): each
part's `pub const STD_TICK_US: u32 = 0` gets the tick in microseconds,
and the constants that make the tick are computed from it: an AVR's
`TICK_PRESCALER` (Timer0's divider, 64 when no tick is given) and
`TICK_CS` (its clock select), an RP2 part's `EXEC_TICK_US` (the micro
executor's period, 1000 when none is given).

`[target] boot2 = "generic_03h"` (Phase 2, task 26) picks the part's
second-stage loader by name (§16.6); it is read into `program.cfg.boot2`,
and the manifest pass refuses a name the part's `BOOT2` has not got, or
any name for a part without `BOOT2`, with one error that lists the names
(`test/thumb/boot2/bad`, `avr`).

- **device** is the part when `--target` is not given (`--target` wins):
  the driver loads `hal.devices.NAME` as it does for `--target`, before
  the program is resolved (`ct_toml_device`, which only reads the key;
  the full read below reports what is wrong with the file).
- **clock** (`ct_parse_clock`) is a whole number of Hz from 1 to 2³² − 1
  (a `Frequency` is a `u32`): `"16.5MHz"`, `"8MHz"`, `"128kHz"`,
  `"1000000Hz"`. `"dynamic"` (doc.pdf's clock changed at run time) is not
  in Phase 1. `[target.PART] clock` applies to the part named PART; it
  takes no other key (`unknown key 'speed' in [target.attiny85]; Phase 1
  overrides clock`); at most `CFG_MAX_CLOCKS` = 8 parts.

The comptime interpreter reads them with the rest of gyr.toml
(`ct_project_load`, docs/comptime.md §3) into `program.cfg`. When it
evaluates a device manifest's `DEVICE` (a const named `DEVICE` in a
module `hal.devices.*`), it puts the configured clock — `[target.PART]
clock` for the part `DEVICE.name` names, else `[target] clock` — into
the value's `clock` field before anything reads it. Everything derives
from that one value, so everything follows: `hal.timer.tick`'s `TICK`
(992 969 ns at 16.5 MHz, `test/manifest/clock/tick.gyr`), `delay`'s
counted loops (docs/avr.md §6.8), the soft UART's bit time (docs/avr.md
§6.9), the manifest pass's reading (`gyr check --manifest` prints
`clock 16500000 Hz`), `gyr timing`'s header and its conversions
(docs/stack.md), and the simulator's time base (`gyr sim PROG.gyr`
builds its device from the manifest, docs/sim.md §2). `gyr build`
writes the clock into the image's record beside it (`PROG.fmt`,
docs/fmt.md §5), and `gyr sim PROG.hex`, which builds nothing, runs at
that clock (`test/fmt/record`).

**`[std]`** (Phase 2 task 34, docs/exec.md §14.1): `exec = "full"` or
`"micro"`, the executor of `async fn main`, and `tick`, the full
executor's resolution (`"1us"`; a whole number of microseconds), read
into `program.cfg.exec` and `tick_us`; any other key is an error
(`test/exec/full/badstd`). A manifest may state the part's default,
`EXEC: Exec = Exec.Micro` (the ATmega328P's) or `Exec.Full`; without it
the full executor runs where `CAPS.datastacks` is true.

**`[memory] data`** (Phase 2 task 30) is the region the data stacks are
split from: `data = "4 KB"` (`"N B"`, `"N KB"`, `"N MB"` or `"N GB"`, KB
being 1024, a decimal point allowed, at most 65535 bytes on a part; on an
AArch64 host each checked stack's reservation, at most 1024 GB, docs/host.md
§13.1; docs/stacks.md §5), read with the rest into
`program.cfg.data`; without it a program with growing arrays gets a
quarter of the part's RAM. A part whose `CAPS.datastacks` is false
refuses a growing array. Any other key of `[memory]` is an error. The
region, the split and their errors are docs/stacks.md §5.

Tests: `test/manifest/clock` (`[target.attiny85]` over `[target]`, the
part from `device`, `TICK`), `test/manifest/clock_bad` (the refusals),
`test/fmt/mhz16` (the soft UART at 16.5 MHz), `test/hw/attiny85/blink`
(the LED's period at 16.5 MHz).

## 14. What the runtime and the simulator find by what it does

The backend, the micro executor and the simulator name no part
(docs/avr.md §1, docs/sim.md §2): what differs from part to part comes
from the manifest, as these constants (types in `hal.device`), each read
by `src/manifest.c` (`read_system`) into `struct manifest` and checked
against the device's own registers. A register is named by its
manifest name; the fields each must have are checked (`SYSTEM.watchdog:
register WDTCR has no field 'wdie'`). Each is optional: what a part does
not state, the backend and the simulator do without (no watchdog: a trap
stops in its loop, docs/avr.md §7; no `TIMER0`: no Timer0 model).

| constant | type | what |
|---|---|---|
| `SYSTEM` | `System` | `reset_flags` (fields `porf`, `wdrf`), `watchdog` (`wdp`, `wde`, `wdce`, `wdie`, `wdif`, and `wdp3` when it has one), `sleep` (`se`, `sm`), `pull_ups` (`pud`), `int_sense` (`isc0`) |
| `TIMER0` | `Timer8` | the AVR's 8-bit Timer/Counter0 block: `control_a`, `control_b` (`cs0`), `count`, `compare_a`, `compare_b`, `prescaler` (`tsm`), and its vectors `overflow`, `match_a`, `match_b` |
| `TIMER1` | `Timer16` | the ATmega's 16-bit Timer/Counter1 block, on `TIMER0`'s prescaler: `control_a` (`wgm1`), `control_b` (`cs1`), `count` (a 16-bit register), `compare_a`, `compare_b`, and its vectors `overflow`, `match_a`, `match_b` (docs/sim.md §8.3.1) |
| `TIMER1` | `Timer8Fast` | the ATtiny85's 8-bit Timer/Counter1, on a prescaler of its own: `control` (`cs1`), `count` (an 8-bit register), `compare_a`, `compare_b`, `top` (OCR1C) and the three vectors (docs/sim.md §8.3.2) |
| `PIN_CHANGES` | `[PinChange; N]` | each pin change interrupt of `INTERRUPTS` and its mask register (bit k enables the interrupt's pins[k]) |
| `USARTS` | `[Usart; N]` | each serial port: `control_a`, `control_b`, `control_c`, `baud`, `data`, and its `tx` pin |
| `USI` | `Usi` | the Universal Serial Interface: `data`, `buffer`, `status` (`usicnt`, `usidc`, `usipf`, `usioif`, `usisif`), `control` (`usitc`, `usiclk`, `usics`, `usiwm`, `usioie`, `usisie`), and its two-wire pins `sda`, `scl` (the simulator's model, docs/sim.md §8.7; hal.usi's pins, docs/drivers.md §2) |
| `FLAGS` | `[Enable; N]` | the field a vector's pending interrupt sets (its flag), for the vectors the simulator models; with `ENABLES` (§12), what makes each interrupt pending and enabled |

The ATtiny85 names `MCUSR`, `WDTCR`, `MCUCR` (sleep, pull-ups and INT0's
sense in one register), `TCCR0A` … `GTCCR`, one pin change bank
(`PCINT0`, `PCMSK`), no USART and its USI (`USIDR`, `USIBR`, `USISR`,
`USICR`; SDA PB0, SCL PB2); the ATmega328P `MCUSR`, `WDTCSR`,
`SMCR`, `MCUCR`, `EICRA`, three banks (`PCMSK0..2`) and `USART0` on PD1.
Ports are found by the AVR's names for them: `PINx`, `DDRx`, `PORTx` of
each port letter its pins name (docs/avr.md §6.2, docs/sim.md §8.1).
The ATmega328P also names `TIMER1` (`TCCR1A`, `TCCR1B`, `TCNT1`, `OCR1A`,
`OCR1B`); the ATtiny85's Timer1, another design, is not named.

**The vector table entry** follows from `DEVICE.arch`: one word (`rjmp`)
on `Avr25`, two (`jmp`) on `Avr5` (docs/avr.md §4).

On a Cortex-M part the micro executor finds the same by what it does
(§16.2): the tick's hooks `exec_tick`, `tick_start`, `exec_tick_ack` and
its period `EXEC_TICK_US`, the `Wake` constant of its vector; TIMER, the
IO bank and UART0 are found by the HAL's Arm files through the device
prelude (§19).

**Hooks.** Three functions every manifest of a part that runs the micro
executor and `hal.pcint` gives, written with its own register names:
`exec_tick()` (Timer0 at clock / 64 with its overflow interrupt, written
whole) and `exec_sleep(mode: Mode)` (sleep enabled in `mode`), which
`exec.micro.run` calls (docs/exec.md §3), and `pcint_on(mask: u8)` /
`pcint_off(mask: u8)` (the pins of port B raise `PCINT0`, or no longer
do), which `hal.pcint` calls. They are reached through the device
prelude (§1), so neither module names a part (docs/exec.md §7).

The full executor's clock (docs/exec.md §14.4) adds four hooks on a
Cortex-M part, the RP2040's over TIMER: `exec_clock()` (TIMER out of
reset, alarm 0's interrupt on), `exec_now() -> u32` (the 1 µs count's
low word), `exec_alarm(at: u32)` (alarm 0 armed at `at`) and
`exec_alarm_ack()` (`#[isr_safe]`, acknowledged); an AVR part's full
executor uses `exec_tick` and `exec_sleep`.

**DMA** (task 37, docs/dma.md §5, §6): a part with DMA gives
`DMA_CHANNELS`, `DMA_COUNT_MAX`, a `DmaChannel<k>` constant `DMAk` per
channel, the DREQ numbers `DREQ_UART0_TX`, `DREQ_UART0_RX`, `DREQ_PIO0`,
`DREQ_PIO1` and the addresses `UART0_DR_ADDR`, `PIO0_BASE`, `PIO1_BASE`;
the hooks `dma_ctrl(size, incr_read, incr_write, treq, chain) -> u32` (a
channel's `CTRL` with the part's field places), `dma_go<n>(read, write,
count, ctrl)`, `dma_busy<n>() -> bool` and `dma_left<n>() -> u32` (channel
n's registers by name); and the **cache hooks** `dma_handoff(addr: u32,
len: u32, writes: bool)` and `dma_return(addr, len, writes)`, which
hal.dma calls with a buffer's bus address, its length in bytes and
whether the DMA writes it, before the channel may touch it and after it
has let it go. They are empty on the RP2040 and the RP2350 (no data
cache), and a part with a data cache cleans the lines at the handoff and
invalidates them at the return. The simulator takes the DMA block's
`channels` and `layout` and each PL011's `dreq` from `BLOCKS`
(docs/sim_rp2.md §8, §13).

The cpu engine's isr mode (docs/program.md §17.11) finds its timer the
same way, on every part: `CPU_TIMER_HZ` (the timer's ticks a second; 0:
the part has none for it, every body runs as a burst), `CPU_TIMER_COUNT`
(its count register's address, which a routine reads at a region's
start), `CPU_TIMER_BITS` (16 or 32), and `#[isr_safe]` hooks per compare
channel (0 for state slot 0, 1 for slot 1): `cpu_timer_now() -> u32`,
`cpu_timer_on0()` / `on1()` (the timer running, the channel's interrupt
on), `cpu_timer_set0(at: u32) -> bool` / `set1` (the compare at `at`'s low
bits, its flag cleared; true when the count has passed it already),
`cpu_timer_ack0()` / `ack1()` and `cpu_timer_off0()` / `off1()`. The
ATmega328P's are Timer1's (normal mode at clk/1, compare A and B), the
RP2040's TIMER's alarms 1 and 2 (`TIMER_IRQ_1`, `_2`), the RP2350's
TIMER0's; the ATtiny85's are stubs (`CPU_TIMER_HZ` 0). The handlers'
vectors are named in the engine's family files (`tick0.avr.gyr`,
`tick0.arm.gyr`), the same on every part of a family.

Tests: `test/avr5/` (a made-up avr5 part, `hal/devices/big5`, built,
analysed and simulated from these tables alone), `test/sim/manifest.sim`
(the ATtiny85's table), `test/exec/m328p/` (the executor and `hal.pcint`
on the ATmega328P).

## 15. Reset values: `#[reset(V)]`

A register's value after a reset is 0 unless its declaration carries
`#[reset(V)]`, `V` an integer literal that fits the register's width
(`#[reset(0x06)] pub reg UCSR0C …`). The type checker reads it into the
register's field table (`reg_info.reset`); nothing generates code from it
yet: it is the datasheet's fact, for gyr lsp's hover over a register
(docs/lsp.md §6), and the simulator still resets every register to 0 but
the ones docs/sim.md names. The ATtiny85's registers all reset to 0
(`MCUSR` to the cause of the reset, which no number says); the
ATmega328P's `UCSR0A` (0x20, `UDRE0` set), `UCSR0C` (0x06, 8N1), `TWSR`
(0xF8), `TWAR` (0xFE) and `TWDR` (0xFF) carry one.

Errors: `#[reset]` without exactly one argument (`#[reset] gives a
register's value at reset: #[reset(V)]`) or on anything but a `reg`
(`#[reset] belongs on a reg declaration`), both the resolver's; an
argument that is no integer literal (`the reset value of register 'B' is
an integer literal`) or does not fit (`register 'A' is 1 byte wide; its
reset value 256 does not fit`), the type checker's.
`test/manifest/err_reset_attr.gyr`, `err_reset_value.gyr`; the hover in
`test/lsp/regs.lsp`.

## 16. A Cortex-M part: the RP2040

`std/hal/devices/rp2040/` (Phase 2, task 24) is the first manifest of a
32-bit part, in two files of the one module `hal.devices.rp2040`:
`manifest.gyr` states the facts, `regs.gyr` declares the 820 registers
(§16.4). What changes from an AVR part, all of it read by
`src/manifest.c` into `struct manifest` and nothing of it naming a part:

**The bus layout.** `DEVICE.arch` is `Arch.ArmV6m`; an architecture whose
name starts with `Arm` is a *bus part*: its registers and its memories
share one 32-bit address space. `DEVICE.io` (`Io` fields are `u32`) is the
range registers may lie in, `bit_end = base` (no instruction reaches a
bit), and the only nesting rule is `base <= bit_end <= end`; a register
must lie in `[base, end)` and in no memory (`MEMORY`, `DEVICE.flash`,
`DEVICE.sram`): `register 'X' at 0x20000010 lies in the memory 'sram' of
P, not in its I/O space`. The RP2040's range is 0x14000000..0xE00FFFFF:
XIP_SSI at 0x18000000, the APB and AHB peripherals, the SIO at
0xD0000000 and the core's own PPB at 0xE0000000 (the NVIC, SysTick and the
SCB, declared like any register so the HAL can name `NVIC_ISER`).
`--manifest` prints such a part's registers with 8-digit addresses and the
reach column `atomic` (it has aliases) or `ldr/str`.

**VECTORS** holds the exceptions by number less one: `VECTORS[0]` is the
reset (exception 1, so "vector 0 is the reset" holds as on AVR), `[1]`
NMI, `[2]` HardFault, `[10]` SVCall, `[13]` PendSV, `[14]` SysTick,
`[15 + n]` external interrupt n. `""` is a reserved entry: it may repeat,
no `#[isr]` can name it, `ENABLES` need not cover it. The manifest pass
checks a bus part's table against `CORTEX`: `15 + irqs` entries, the five
system exceptions named, ARMv6-M's reserved entries (3..9, 11, 12) `""`.
The vector table's entry for `VECTORS[k]` is at `CORTEX.vectors + 4 × (k +
1)`; the word at `CORTEX.vectors` is the initial MSP. The RP2040 lists its
26 interrupts by the datasheet's names (`TIMER_IRQ_0` … `RTC_IRQ`) and
`""` for lines 26..31.

| constant | type | holds |
|---|---|---|
| `CORTEX` | `Cortex` | `prio_bits` (NVIC priority bits, 2), `irqs` (external interrupts, 32; at most 32 on ARMv6-M), `vectors` (VTOR when the program starts: 0x10000100, after boot2; 256-byte aligned, in an executable region), `stacks` (each core's initial MSP, core 0 first, 8-aligned tops of RAM regions, as many as `CAPS.cores`: SCRATCH_Y's top 0x20042000 and SCRATCH_X's 0x20041000), `systick_ref` (SysTick's reference clock: the watchdog's 1 MHz tick), `cpuid`, `launch` (how core 0 starts the others: `"sio-fifo"`, the bootrom's FIFO handshake, task 36) |
| `MEMORY` | `[Region; N]` | the memory map: `name`, `start`, `size`, `access` (`r`, `rw`, `rx`, `rwx`), and the simulator's access cost (`cost`, `wait`, and a cache's `miss` per `line`, docs/sim_cm.md §6); regions do not overlap, and `DEVICE.flash` and `DEVICE.sram` each lie in one. The RP2040: `xip` (2 MB, rx, a 48-cycle miss per 8-byte line, the model's figure), `sram` (264 KB, rwx) |
| `BLOCKS` | `[Block; N]` | the peripheral blocks by what they are: `model` (the simulator's, docs/sim_rp2.md), `name`, `base`, `size`, `cost`, `wait` and `params` (`[Param]`, at most `MF_MAX_PARAMS` = 4: `reset` its bit in RESETS_RESET, `irq` its first interrupt, `unit`, `hz`, `dreq` its first DMA request line); inside `DEVICE.io`, not overlapping |
| `ATOMIC` | `[Atomic; N]` | ranges of the I/O space whose registers have atomic aliases: a store to the register's address + `xor` flips the bits written, + `set` sets them, + `clear` clears them (RP2040 datasheet §2.1.2: 0x1000, 0x2000, 0x3000 over 0x40000000..0x503FFFFF) |
| `ALIASES` | `[Alias; N]` | a register whose set, clear and xor are registers of their own, by name (the SIO's `GPIO_OUT`, `GPIO_OE`, `GPIO_HI_OUT`, `GPIO_HI_OE`) |
| `XOSC`, `PLL_SYS` | `Frequency`, `Pll` | the crystal (12 MHz on the Pico) and the system PLL's settings that make `DEVICE.clock` (§16.3) |
| `BOOT2` | `[Boot2; N]` | the second-stage loaders (§16.6) |
| `UF2` | `Uf2` | how the part is flashed by copy: its UF2 family ID, its drive's Board-ID and volume name (§16.6, docs/flash.md §9) |

**Atomic aliases on the register table.** Every register in an `ATOMIC`
range gets `mf_reg.set`, `.clr` and `.xor` (its address plus the
offsets); an `ALIASES` entry gives them the named registers' addresses.
A declared register where an alias falls is an error (`register 'B' at
0x40001000 lies where the xor alias of 'A' is (0x40000000 + 0x1000,
ATOMIC)`), as is a register both tables give aliases. `--manifest` prints
the ranges and the named aliases under `aliases`.

The manifest pass's errors for these tables are at the constant
(`test/manifest/cm/badcm*.gyr`, `badavr.gyr`: an ArmV6m part without
`CORTEX`, `CORTEX` on an AVR part, a type that is not the table's, every
check above).

### 16.1 What the Thumb backend (task 25) can rely on

After the manifest pass, for a part whose `p->manifest->arch` is
`"ArmV6m"` and whose `cortex.present` is 1:
- every register's 32-bit address (`mf_reg.addr`), size (`size`, 4 on the
  RP2040) and field table (`decl->reg`: `lsb`, `width`, access per field;
  `manifest_field` returns a 32-bit mask), and the IR's `field_rmw` with
  the register's address, the field's mask and width, and `keep`, the
  other `rw` bits;
- `mf_reg.set`, `.clr`, `.xor`: nonzero when the register has atomic
  aliases; a 1-bit (or any) field write of constant c to such a register
  can be one store of `c << lsb` to `set` and of `~c << lsb & mask` to
  `clr` (or of the mask to `set` or `clr` for a 1-bit field), with no
  read: the alias does the read-modify-write in the peripheral. A `w1s`
  field (the NVIC's ISER) keeps nothing, so its field write is one store
  without a read anyway;
- `cortex.vectors` (where the table goes), `cortex.stacks[0]` (the initial
  MSP), `cortex.irqs` and the `VECTORS` layout above for the table's
  length and each `#[isr]`'s slot, `cortex.prio_bits`;
- `regions` (`MEMORY`: the flash to place code in, the SRAM for `.data`,
  `.bss` and `.ramtext`, the XIP miss cost and line for `gyr timing`'s
  "bounded (XIP miss cost N)": the miss of the region the code runs from,
  docs/stack.md §10.2), `DEVICE.flash`,
  `DEVICE.sram`;
- `caps.cores`, `cortex.launch`, `SHARED` and the hooks of §22 for task 36;
- the clock: `clock_hz` (the configured clk_sys), `xosc_hz`, `pll`, and the
  manifest's `fn clock_init()` (§16.3), which the startup calls before
  `main`.
The RP2040 manifest has no `ENABLES`: an interrupt is enabled at the NVIC
(`NVIC_ISER` bit n for `VECTORS[15 + n]`) and in its block, and the
backend may keep the full vector table.

### 16.2 Pins and the names of the facts

The RP2040's 30 GPIOs of bank 0 are `GPIO0..GPIO29`, `Pin { port: b'0',
bit: n }`; `INTERRUPTS` gives all of them to `IO_IRQ_BANK0`, which senses
low and high levels and either edge (so every `Edge`). `pullup`,
`pulldown`, `low`, `change`, `falling` and `rising` are its prelude names.
For the micro executor and the HAL (Phase 2 task 25, docs/exec.md §13)
it names, as the AVR manifests do (§9–§11, §14):

| name | what |
|---|---|
| `TIMER_IRQ_0` … `RTC_IRQ`, `SYSTICK`, `PENDSV` | `Wake` constants after the vectors (`Wake { vector: 15 }`): the micro executor asks `cpu.bound(TIMER_IRQ_0.vector)`, a program names its wake sources |
| `enum Mode { Idle }` | the core's one sleep, WFI, from which every enabled interrupt wakes it with every clock running; there is no `SLEEP` table, so `#[wake]` checks nothing |
| `EXEC_TICK_US` | the micro executor's tick, 1000 µs of TIMER's count (`hal.timer.tick`'s `TICK`) |
| `fn exec_tick()` | TIMER out of reset, alarm 0 one period ahead, its interrupt on at TIMER and the NVIC (§14's hook) |
| `fn tick_start()` | the same for `.block()` (§11), unless the tick runs already |
| `fn exec_tick_ack()` | the tick's handler: alarm 0 acknowledged and armed one period after its last match (no drift), `#[isr_safe]` |

### 16.3 The clock tree

`DEVICE.clock` on the RP2040 is the clk_sys the startup configures,
125 MHz (the pico-sdk's), and `DEVICE.osc` the ring oscillator it starts
from (6.5 MHz nominal). `[target] clock` (§13) replaces `DEVICE.clock` as
on AVR; the manifest computes `PLL_SYS` for it at comptime (`pll_for`:
the highest VCO in 750..1600 MHz, `XOSC × fbdiv`, that `postdiv1 ×
postdiv2` divides exactly, as the pico-sdk's `vcocalc.py` picks: 125 MHz
is 1500 / 6 / 2, 133 MHz 1596 / 6 / 2), and the manifest pass checks that
`XOSC / refdiv × fbdiv / (postdiv1 × postdiv2)` is `DEVICE.clock` exactly:
`PLL_SYS (refdiv 1, fbdiv 0, postdiv 1 and 1) makes 0 Hz of the 12000000
Hz crystal, and DEVICE.clock is 133330000 Hz` (`test/manifest/rp2040/
clock_bad`, `clock133`). `--manifest` prints the crystal and the PLL
under `xosc`.

`pub fn clock_init()` is the hook the startup calls (task 25), written
with the manifest's own register names: the crystal on and stable,
clk_sys on clk_ref while clk_ref moves to the crystal, PLL_SYS out of
reset and locked at `PLL_SYS`'s settings, clk_sys from the PLL through
its glitchless mux, clk_peri from clk_sys, the watchdog's tick every
`XOSC / 1 MHz` cycles of clk_ref. It type-checks against `regs.gyr` with
every program for the part (`test/manifest/rp2040/ok_regs.gyr` calls it),
and `test/sim/rp2/clocks.s` runs the same sequence on the simulator.

### 16.4 regs.gyr and tools/svd2gyr

`regs.gyr` is generated from the SVD of the pico-sdk 2.0.0
(`src/rp2040/hardware_regs/RP2040.svd`, BSD-3-Clause; sha256 recorded in
the file's header) by `tools/svd2gyr.c`, then formatted and corrected
by hand, the corrections listed in its header (the NVIC's set and clear
registers get a field per interrupt, `w1s` and `w1c`). The SVD itself is
not in the tree (2.6 MB of data the build never reads); the header names
the version, the hash and the command, which regenerate the file.

`svd2gyr FILE.svd [PERIPH[=PREFIX]]...` is libc-only C, a reader of the
few XML elements a register file needs (peripheral, register, field;
`derivedFrom`; `bitRange`, `bitOffset`/`bitWidth`, `lsb`/`msb`; `access`,
`modifiedWriteValues`, `resetValue`, `size`; the device's defaults;
comments and declarations skipped; `dim` and clusters refused). It
prints a `reg` per register, named `PREFIX` (default `PERIPH_`) + its
name, a numbered instance's family dropped (UART0's `UARTDR` is
`UART0_DR`); fields lower case from bit 0 up, `_` for the bits no field
covers, a keyword of Gyr (or `access`, `bits`) with a trailing `_`, a
leading digit with `f`; a register without fields or with one field over
its whole width a plain `uN`; `read-only` `ro`, `write-only` `wo`,
`oneToClear` `w1c`, `oneToToggle` `w1t`, `oneToSet` `w1s`, one kind for
every field as `access K`, else `access { f: K }`; `#[reset(V)]` when not
0. Overlapping fields, a field outside its register, two fields of one
name and an unknown peripheral are errors (exit 1). meson builds it
beside gyr (`build/svd2gyr`); `test/svd2gyr.sh` (in
`test/run.sh` as `tools:svd2gyr`) converts `test/tools/mini.svd` and
compares with `mini.expected`, and checks `bad.svd`'s refusal.

### 16.5 The access rules on the RP2040

§3's rules hold unchanged on 32-bit registers:
`test/manifest/rp2040/ok_regs.gyr` (whole writes of w1c and wo registers,
field writes of w1s and rw fields, reads, `clock_init`),
`err_write_ro.gyr` (a read-only register or field: `TIMER_TIMELR`,
`RESETS_RESET_DONE.uart0`, `XOSC_STATUS.stable`, `PLL_SYS_CS.lock`),
`err_read_wo.gyr` (`SIO_GPIO_OUT_SET`, `TIMER_TIMEHW`, `SIO_FIFO_WR`),
`err_range.gyr` (a constant wider than its field, a write of reserved
bits) and `err_w1c.gyr` (`TIMER_INTR |= 1`, `TIMER_ARMED = TIMER_ARMED`,
the FIFO's error flags through a local, `NVIC_ICER`).

### 16.6 The second stage and flashing by copy: `BOOT2`, `UF2`

The RP2040's boot ROM (datasheet §2.8.1) reads the first 256 bytes of
flash into SRAM at 0x20041F00, checks that their last four bytes are the
CRC-32 of the other 252 (polynomial 0x04C11DB7, from 0xFFFFFFFF, most
significant bit first, no reflection, no final XOR: CRC-32/MPEG-2), and
calls them in Thumb state; a wrong CRC and the part comes up as its USB
drive instead. Those bytes, the **second stage**, set the flash interface
up for execute-in-place and enter the program through its vector table.
A manifest states them by what they do:

| field of `Boot2` | what |
|---|---|
| `name` | as `[target] boot2` names it |
| `image` | the bytes (`[u8]`), placed at `DEVICE.flash.start` |
| `code` | how many of them, from the start, are instructions (the listing's; the rest is the pool, zeros, the CRC) |
| `load` | where the boot ROM copies them and runs them |
| `crc` | the last four bytes are the CRC-32/MPEG-2 of the others, little-endian, and the boot ROM checks it |

`BOOT2` lists a part's second stages; `[target] boot2` picks one (§13),
the first by default. The manifest pass (`read_boot2`) refuses, at the
constant: no `CORTEX`; an image that does not fit between
`DEVICE.flash.start` and `CORTEX.vectors`; a `code` that is odd or larger
than the image; a `load` that is not word-aligned in an executable RAM
region of `MEMORY` for the image's length; with `crc`, last four bytes
that are not the CRC of the others (it computes it again in C:
`crc32_mpeg2`, docs/flash.md §9.1). It reads the chosen one into
`manifest.boot2` (`name`, `bytes`, `size`, `code`, `at`, `load`, `crc`),
which the Thumb backend puts in front of the image (docs/thumb.md §2) and
the simulator's boot ROM start checks and copies (docs/sim_rp2.md §2.1).
`--manifest` prints it under `boot2`.

The RP2040's are two (`boot2.gyr`, built by the comptime Thumb assembler,
docs/thumb.md §14): `w25q080`, the pico-sdk's sequence for the Pico's
flash (quad I/O, continuous read), and `generic_03h` (serial 0x03 reads,
any flash). Both are 256 bytes loaded at 0x20041F00 with `crc: true`.
The RP2350 needs none (its boot ROM sets up XIP itself and finds the
image by its IMAGE_DEF block, §20.2): its manifest has no `BOOT2`; one
would come only with a project asking for XIP tuning.

`UF2` (a `Uf2`: `family`, `board`, `volume`) says the part is flashed by
copying a UF2 file to the USB drive its boot ROM shows in BOOTSEL mode
(docs/flash.md §9): the family ID its blocks carry (RP2040 0xE48BFF56),
the `Board-ID:` the drive's `INFO_UF2.TXT` gives (`RPI-RP2`) and the
drive's volume name (`RPI-RP2`). With it, `gyr build` writes `NAME.uf2`
and `gyr flash`'s default programmer is `uf2`. The pass refuses an empty
Board-ID or volume, or a volume with a `/`; `--manifest` prints it under
`uf2`. Tests: `test/manifest/cm/badboot2*.gyr` (a CRC that is wrong, a
`UF2` without a Board-ID, an image too large, a load address in no RAM),
`test/manifest/rp2040/clock133` (the dump).

### 16.7 Flashing and debugging through a probe: `SWD`

`SWD` (a `Swd`, task 43) says how a CMSIS-DAP probe reaches the part over
SWD and how its boot ROM flashes it (docs/flash.md §10); `src/dap.c` and
`src/flash_dap.c` name no part and read everything from it:

| field of `Swd` | what | RP2040 | RP2350 |
|---|---|---|---|
| `dpidr` | what the SW-DP's DPIDR reads; bits 15:12 are its version (2: ADIv5, 3: ADIv6, whose APs are addressed by base) | 0x0BC12477 | 0x4C013477 |
| `targetid` | what TARGETID reads (DP bank 2, DPv2 on) | 0x01002927 | 0x00040927 |
| `targetsel` | the TARGETSEL that selects core 0's DP on a multidrop bus; 0: not multidrop | 0x01002927 (core 1's 0x11002927, the rescue DP's 0xF1002927) | 0 |
| `ap` | core 0's MEM-AP: its number (ADIv5) or base address (ADIv6) | 0 | 0x2000 (core 1's 0x4000, the RP-AP 0x80000) |
| `rom_at`, `rom_magic` | where the boot ROM holds its magic, and the bytes (the version byte follows) | 0x10, 'M' 'u' 1 | 0x10, 'M' 'u' 2 |
| `table` | the address of the halfword pointing at the boot ROM's function table | 0x14 | 0x14 |
| `flags` | 0: (code, address) halfword pairs; else entries carry flags (a halfword per flag set) and these are taken | 0 | 0x0004 (Arm Secure) |
| `setup` | `[RomCall]` (`code`, `arg`): called first, the argument in r0 | none | `SR` 1 (the boot ROM's state, this core), `RA` (the flash's address translation) |
| `functions` | the six two-letter codes: connect, exit XIP, erase, program, flush, enter XIP | IF EX RE RP FC CX | the same |
| `scratch` | 8 KB of SRAM the flash algorithm may use (trampoline, stack, a sector) | 0x20000000 | 0x20000000 |
| `sector`, `block`, `block_cmd` | bytes one erase clears; the erase function's block size and command | 4096, 65536, 0xD8 | the same |
| `rom_cpacr` | the CPACR bits the boot ROM leaves set when it enters the image, which its functions need (RCP instructions); 0 on a core without CPACR. The startup keeps them (docs/thumb.md §3); the simulator starts each core with them and faults a reboot without them (docs/sim_rp2.md §2.3) | 0 | 0x0000C000 (CP7, the RCP: pico-bootrom-rp2350 `arm8_bootrom_rt0.S`) |

The CPUID the probe checks is `CORTEX.cpuid`'s part number (bits 15:4),
the flash's place `DEVICE.flash`, and the image's UF2 family names a UF2
file's part. The manifest pass (`read_swd`) refuses, at the constant, 1
to 8 bytes of magic not given, more than `MF_MAX_ROMCALLS` (4) setup calls,
other than six functions, a code that is not two letters, a sector that is
not a power of two of at least 256 bytes, and a scratch that is not the
word-aligned start of 8 KB in `MEMORY`; it reads it into `manifest.swd`,
and `--manifest` prints it under `swd`. The RP2040's values are its
datasheet's (§2.3.4.2, §2.8.3); the RP2350's are taken from OpenOCD's
rp2350 configuration and rp2xxx flash driver and the RP2350 datasheet's
SWD and boot ROM chapters as recalled, not checked on a board: docs/flash.md
§10.5 lists them, and test/hw/rp2350/probe.sh checks them. Tests:
`test/manifest/rp2040/clock133` (the dump), test/unit/test_dap.c and
test/dap.sh (docs/flash.md §10.9).


## 17. The capability set and the tiers

doc.pdf, "Targets & tiers": "What a library can rely on is a capability
set that each target's manifest declares; the four tiers are named
presets of those sets". A manifest declares `CAPS: Caps` (`hal.device`):

| field | meaning (doc.pdf's table) |
|---|---|
| `softfloat`, `softfloat64` | flash for the soft f32 routines (needs ≥ 8 KB), and for f64 (needs softfloat and ≥ 32 KB) |
| `fpu32`, `fpu64` | hardware float (`fpu64` needs `fpu32`) |
| `exact_timing` | the core runs from SRAM or uncached flash, so cycle counts are exact |
| `datastacks` | RAM to spare for a `[memory] data` region (needs ≥ 1 KB) |
| `dma`, `radio`, `usb` | the peripherals |
| `cores` | cores that run Gyr programs (≥ 1; a Cortex-M part's `CORTEX.stacks` has one per core) |
| `programs` | the engine of the `program` construct (`"pio"`), `""` for none |

Beside `CAPS`, `RADIO: [Str; N]` says what the radio speaks (`wifi`,
`ble`, `802.15.4`; at most `MF_MAX_KINDS` = 8, none twice; listed exactly
when `CAPS.radio` is true). The set writes it `radio = [wifi, ble]`.
Errors at the constant: `RADIO names 'X', which is no radio (…)`, `RADIO
names 'X' twice`, `RADIO lists what the radio speaks, and CAPS.radio is
false`, `RADIO lists no radio, and CAPS.radio is true`. A part's
accelerators enter the set through `ACCEL` (§27), one `accel.X` per
accelerated trait whose engine the part has (docs/deps.md §7).

`ram` and `flash` are `DEVICE.sram.size` and `DEVICE.flash.size`. The
three parts: the ATtiny85 `ram = 512 B, flash = 8 KB, exact-timing,
cores = 1` (no softfloat: doc.pdf gives it to "ATmega328 and up"); the
ATmega328P `ram = 2 KB, flash = 32 KB, softfloat, softfloat64,
exact-timing, datastacks, cores = 1`; the RP2040 `ram = 264 KB, flash =
2 MB, softfloat, softfloat64, datastacks, dma, usb, cores = 2, programs =
pio` (no `fpu32`; not `exact_timing`, it runs from the XIP cache). The
manifest pass checks each claim against what it needs, at `CAPS`.
`CAPS` is the one declaration of the set: nothing else in a manifest
states a capability or a tier, except that each engine of `ACCEL` (§27)
adds `accel.NAME` to it (the RP2350's `accel.sha256, accel.rng,
accel.crc32`, the RP2040's `accel.crc32`), which a package's `requires`
names (docs/accel.md §7).

**The tier** is computed, never stated, from the presets of docs/deps.md
§7: tier 0, 1 and 2 for the three parts. `--manifest` prints the set
(written as docs/deps.md §7 writes it) and the tier under `caps` and
`tier`.

**A package's `requires` and `tier`** are checked against the set by the
manifest pass, through `deps_check_caps` (`src/deps.c`): the grammar, the
presets, the check and its messages are docs/deps.md §7, for project
dependencies and standard library drivers alike. Tests:
`test/manifest/caps/` (`err_attiny85`, `err_atmega328p`, `ok_rp2040`,
`err_names`, with the packages `fast`, `soft`, `odd`) and
`test/deps/caps*/`.

## 18. gyr device list

    gyr device list [FILE.gyr]

loads every manifest of the standard library's `hal/devices/` (sorted, at
most `DEVICE_MAX` = 64), as `--target NAME` loads it, and prints a line
per device: its name, arch, clock, tier and capability set. With a
program, each device's line is followed by whether `gyr check --target
NAME FILE` passes on it, or how many errors it reports and the first
(a package's tier or requirement the part does not meet, a vector the part
does not have): which parts the program can be built for. Exit 0 unless a
manifest fails to load; `gyr device` without `list` is a usage error
(exit 2), `gyr device add` is not implemented. At Phase 2 task 24 it
lists the ATmega328P, the ATtiny85 and the RP2040, and since task 27 the
RP2350 (`test/manifest/caps/list.gyr`, `test/cli/device_usage.gyr`); the
architecture's column is ten characters wide (`ArmV8mMain`). Since Phase 3
task 56 it lists the ESP32-C3 and the ESP32-C6 too, and a part that names
its cores (CORES, §25) gets a line per core under its own: the core's
name, ISA, clock, tier, its RAM region's size, its default executor and
how it starts (`core lp   rv32imac   20 MHz    tier 0  16384 bytes in
lp_sram, exec = micro, loaded by hp via PMU`).

## 19. A part's family: `NAME.avr.gyr`, `NAME.arm.gyr` and `NAME.esp.gyr`; a host's

The HAL offers the same modules on every part (`hal.gpio`, `hal.timer`,
`hal.uart`, `hal.pcint`, `hal.power`, `exec.event`, `exec.micro`, …)
though their registers differ beyond what a manifest's hooks can hide:
an AVR port has `PORTB` and an RP2040 pin a `GPIOn_CTRL` and the SIO's
masks. So a module directory may hold, beside `NAME.gyr`, a file per
**family** of parts: `NAME.avr.gyr` and `NAME.arm.gyr`. For a program
whose part is of family F, a module loads `NAME.F.gyr` in place of
`NAME.gyr` and skips the other families' files; a `NAME.gyr` with no file
for F is loaded as before (`src/module.c`, `file_wanted`). The family is
the architecture's: `arm` for an `Arm*` or `Rv32` `DEVICE.arch` (§16,
§24), `avr` for every other, and for a program without a part. The front
end knows it before anything is loaded: `--target`'s manifest says it
(its text is read for `arch: Arch.Arm` and `arch: Arch.Rv32`); when the part comes from gyr.toml or from a
`use` of its manifest and is of another family than that guess, the
program is loaded once more with the right one (`driver.c`, `front_end`;
the load options' `family`, `deps_opts.family`). So an AVR program loads
exactly the files it did before Phase 2, in the same order. A RISC-V
part that states no family (the RV32 test parts, §24.4) is so of the
`arm` family: its HAL is the RP2 family's.

The standard library's Arm files (docs/exec.md §13): `std/exec/event/
event.arm.gyr`, `std/exec/micro/micro.arm.gyr`, `std/hal/gpio/gpio.arm.gyr`,
`std/hal/gpio/edge/edge.arm.gyr`, `std/hal/timer/tick/tick.arm.gyr`,
`std/hal/pcint/pcint.arm.gyr`, `std/hal/power/power.arm.gyr`,
`std/hal/uart/uart.arm.gyr` and `std/hal/uart/irq/irq.arm.gyr` (a module
of the Arm family only: on AVR it has no file). `hal.timer`, `hal.cpu`,
`hal.traits`, `std.fmt` are one file for every part.

**A family the manifest states** (Phase 3 task 56). A manifest may say
its family: `pub const FAMILY: Str = "esp"` (the ESP32-C3 and -C6). The
front end reads that line of `--target`'s manifest before anything is
loaded, and the loaded manifest's FAMILY after (`target_family`,
`device_family` in `src/driver.c`); without one the family is the
architecture's as above. The ESP family **falls back on the Arm
family's files** (`family_parent` in `src/module.c`): of `NAME.gyr`,
`NAME.arm.gyr` and `NAME.esp.gyr`, an ESP part loads its own file, else
the Arm one, else `NAME.gyr` — an ESP part's registers sit on a 32-bit bus
as a Cortex-M part's do, and the Arm files that rest on the manifest's
hooks alone (`exec.event`'s statics and wakes, the full executor's
waker and queue) serve it unchanged. The ESP family's own files are §24.6's.
So the two kinds of RISC-V part coexist: the RV32 test parts state no
family and load the Arm files; the ESP parts state `esp` and load their
own, else the Arm ones.

**A host's family** (Phase 4 task 81, docs/host.md §14). For a host
(`--host NAME`, `[target] host`, or a `hal.hosts` module a file uses) the
family is its operating system, the part of its name before the first
`-` or `_` — `macos`, `linux`, `windows` — and it **falls back on
`host`**, the files every host shares: of `NAME.gyr`, `NAME.host.gyr` and
`NAME.macos.gyr`, a macOS host loads its own file, else the host one,
else `NAME.gyr` (`family_parent`, `host_family` in `src/driver.c`; a host
from gyr.toml loads the program again with its family, as a part does).
A part never loads a host's files, nor a host a part's. The host files:
`std/exec/event/event.host.gyr` and `clock.host.gyr`,
`std/exec/full/start.host.gyr`, `std/hal/timer/timer.host.gyr`,
`std/hal/timer/tick/tick.host.gyr` (docs/exec.md §16); std.os's OS files (`std/os/sys/sys.macos.gyr`,
`sys.linux.gyr`, `std/os/wake/source.macos.gyr`, `source.linux.gyr`, and the
pending `.linux.gyr` and `.windows.gyr` files, docs/os.md §1, §7).

## 20. A Cortex-M33 part: the RP2350 (task 27)

`std/hal/devices/rp2350/` is the second Cortex-M manifest, in the same
two files: `manifest.gyr` and `regs.gyr` (1474 registers, generated by
tools/svd2gyr from the pico-sdk 2.0.0's RP2350.svd, its sha256 and
command line in the header, §16.4; two hand corrections, also named
there: the NVIC's set/clear registers split into word 0, named by
interrupt, and word 1 (`NVIC_ISER1` …), and TIMER0/1's `TIMERAWH`/`L`
renamed from the SVD's `AWH`/`AWL`). Everything §16 says holds; what
differs:

**The architecture.** `DEVICE.arch` is `Arch.ArmV8mMain` (the enum
`Arch` gained it): the Thumb backend selects Thumb-2 for it (docs/
thumb.md §6.10), the simulator's core is ARMv8-M Main (docs/sim_cm.md
§3.1), and the manifest pass's reserved vector entries are ARMv8-M's
(MemManage, BusFault, UsageFault and SecureFault at 4..7 and the
DebugMonitor at 12 may be named; 8..10 and 13 stay `""`). `CAPS.fpu32`
is true for the first time: f32 in the IR (docs/ir.md §2.6), the FPU in
the simulator. `CORTEX`: `prio_bits` 4, `irqs` 52, `vectors`
0x10000000 (no second stage before it), `stacks` 0x20082000 (SRAM9's top)
and 0x20081000, `cpuid` 0x411FD210. `DEVICE`: the 12 MHz crystal, 150
MHz, flash 4 MB, SRAM 520 KB, I/O from 0x40000000.

**The clock tree** (`clock_init`, §16.3's shape): the crystal, clk_ref
from it, PLL_SYS 1500 MHz divided by 5 and 2 (`PLL_SYS`, checked by
`pll_for` as on the RP2040), clk_sys from the PLL, clk_peri from clk_sys,
and the TICKS block's PROC0 and TIMER0 generators at 1 µs from clk_ref
(the RP2350 has no watchdog `TICK` register; docs/sim_rp2.md §12).

**Vectors.** 67 entries: the 16 exceptions, then the datasheet's 52
interrupts. TIMER0's four interrupts are named `TIMER_IRQ_0` …
`TIMER_IRQ_3` (the datasheet's `TIMER0_IRQ_n`), so hal.timer and hal.power
bind them by the RP2040's names; TIMER1's are `TIMER1_IRQ_n`.

**What the shared HAL asks of a part** (the files of §19 are one per
family, so the RP2040's and the RP2350's code is the same; a difference
is a constant or a hook of the manifest):

| name | RP2040 | RP2350 | used by |
|---|---|---|---|
| `PAD_ISO: bool` | false | true: a pad is isolated at reset (`ISO`, bit 8) | hal.gpio clears it when it gives a pin a function or makes it an output |
| `BANKS_RESET: u32` | `1 << 5 \| 1 << 8` | `1 << 6 \| 1 << 9` | hal.gpio's `banks_on`: IO_BANK0 and PADS_BANK0 in RESETS |
| `fn uart0_irq_on()` | `NVIC_ISER.uart0_irq = 1` | `NVIC_ISER1.uart0_irq = 1` | hal.uart.irq: UART0's interrupt is 20 on the one, 33 on the other |
| `fn exec_tick()`, `tick_start()`, `exec_tick_ack()` | TIMER's alarm 0 | TIMER0's alarm 0 | hal.timer.tick (§11) |
| `fn tick_us() -> u32`, `tick_armed() -> bool` | `TIMER_TIMERAWL`, `TIMER_INTE.alarm_0` | `TIMER0_…` | the standard library's tests (`std/hal/timer/tests`, `std/hal/power/tests`), which run on both parts |
| `fn exec_clock()`, `exec_now() -> u32`, `exec_alarm(at)`, `exec_alarm_ack()` | TIMER's count and alarm 0 | TIMER0's | the full executor's clock (docs/exec.md §14.4) |
| `PIO_BLOCKS: u32`, `PIO2_BASE`, `DREQ_PIO2`, `fn pio2_*` | 2; the hooks empty | 3; PIO2's registers | the PIO engine's third block (docs/program.md §14.5) |

**BLOCKS** name the same models with the parameter `layout 2` where the
RP2350 moved registers (docs/sim_rp2.md §12), the new `ticks` block, and
RESETS's parameters `all` and `boot`; the PIO has three blocks.

### 20.1 The UF2 family

`UF2 { family: 0xE48BFF59, board: "RP2350", volume: "RP2350" }`: `gyr
build` writes `NAME.uf2` with the RP2350's family (its "ARM secure"
image family) and `gyr flash` copies it to the drive whose
`INFO_UF2.TXT` says `Board-ID: RP2350`; an RP2040 image is refused there,
naming both parts (docs/flash.md §9.2).
The RP2350's `SWD` (§16.7) is an ADIv6 debug port with core 0's AP at
0x2000, not multidrop, and a boot ROM table with flags; a probe flashes it
as it does the RP2040 (docs/flash.md §10.5).

### 20.2 The IMAGE_DEF block: `IMAGE_DEF`

`pub const IMAGE_DEF: ImageDef` (`ImageDef { words: [u32], within: u32 }`,
std/hal/device) is the metadata block the boot ROM needs to enter an
image (datasheet §5.9.3), as words built from named constants: the start
marker 0xffffded3, the IMAGE_TYPE item `0x42 | 1 << 8 | flags << 16` with
the flags of an executable (1), secure (2 << 4), for Arm (0 << 8) on the
RP2350 (1 << 12), the LAST item `0xff | 1 << 8` (its size: the items'
one word), the link 0 and the end marker 0xab123579; `within` (4096) is
how far into flash the boot ROM looks. The manifest pass checks the
block's shape (`read_imagedef`: the markers, every item's size within
the block, the LAST item's size, at most `MF_MAX_IMAGEDEF` = 64 words;
`IMAGE_DEF needs CORTEX`) and `--manifest` prints it (`imagedef …`). The
Thumb backend puts the words right after the vector table (docs/thumb.md
§2.1); the simulator's boot ROM finds and checks them (docs/sim_rp2.md
§2.2). A part without `IMAGE_DEF` (the RP2040) has no block.

### 20.3 The boot ROM's USB boot: `fn rom_bootsel()`

`hal.power.bootsel()` (docs/exec.md §13.2) calls the hook `pub fn
rom_bootsel()` of the part's manifest, which reboots it into its boot
ROM's USB boot (BOOTSEL) and returns only when it cannot. It is written
with hal.cpu's `rom_u16` and `rom_call` (docs/thumb.md §6.14), finding
the function as the pico-sdk's `rom_func_lookup` does, so the ROM's
layout is the manifest's and nothing of it is in src/:

- the RP2040: `rom_table_lookup(table, code)` is the halfword at 0x18,
  the function table the halfword at 0x14; `reset_usb_boot` (`'U' 'B'`)
  is called with `(0, 0)` (no activity pin, both interfaces);
- the RP2350: `rom_table_lookup(code, mask)` is the halfword at 0x16,
  asked for the Arm Secure entry (0x0004, as `SWD.flags`); `reboot`
  (`'R' 'B'`) is called with `(0x0102, 10, 0, 0)`: BOOTSEL (2) and
  NO_RETURN_ON_SUCCESS (0x100) after 10 ms, no activity pin, both
  interfaces. The watchdog counts the delay on the TICKS block's
  WATCHDOG generator, which the hook starts first (1 µs from clk_ref;
  `clock_init` starts PROC0 and TIMER0 only).

The Thumb bit is or'ed into each address the ROM gives. A part without
the hook has no `bootsel` (the call is refused: no such item). The
simulator's stand-in of the boot ROM, built from `SWD` (docs/sim_rp2.md
§2.3), answers both lookups and ends the run at the reboot.

`hal.power.bootsel_after(ms)` and `bootsel_cancel()` call the hooks `pub
fn rom_bootsel_after(ms: u32) -> bool` and `pub fn rom_bootsel_cancel()`
(every manifest with `rom_bootsel` has them):

- the RP2350: `reboot` called with `(0x0002, ms, 0, 0)`, BOOTSEL without
  NO_RETURN_ON_SUCCESS, which arms the watchdog and returns BOOTROM_OK
  (datasheet §5.4.8.24; pico-bootrom-rp2350 `src/main/arm/varm_apis.c`:
  the watchdog stopped, the BOOTSEL vector into `SCRATCH2..7`, `LOAD` =
  ms × 1000, `ENABLE`); true when it gave 0. `ms` is clamped to 16 777:
  `LOAD` has 24 bits of 1 µs ticks (pico-sdk `WATCHDOG_LOAD_BITS`) and
  the ROM does not clamp. The cancel clears `WATCHDOG_CTRL` (`ENABLE`
  off, as the ROM's own first step) and `WATCHDOG_SCRATCH4`, the vector's
  magic (datasheet §5.2.4);
- the RP2040: `reset_usb_boot` has no delay, so `rom_bootsel_after`
  gives false and the cancel does nothing; likewise on the parts whose
  `rom_bootsel` does nothing (the RP2350's Hazard3 cores, the RV32 test
  parts).

### 20.4 The part's reset: `fn system_reset()`

A Cortex-M manifest may have `pub fn system_reset()`, which resets the
whole part and does not return. When it has one, the trap handler and the
guards' handler call it after the `#[trap]` hook in place of AIRCR's
SYSRESETREQ, and `hal.cpu.restart` (so `hal.power.reset()`) calls it too
(docs/thumb.md §6.5, §7); it is an entry point (`IRF_RESET`, `reset` in
the IR dump, "the reset" in `gyr size --why`). The Thumb backend makes it
code only when something can call it (a check or a trap, the restart
intrinsic, a call or reference in the program, a guard build: docs/thumb.md
§7), so a program that can neither trap nor restart does not carry its
bytes (32 on the RP2350). Without it they write AIRCR as before.

The RP2350 has one because its AIRCR.SYSRESETREQ "resets only the core on
which SYSRESETREQ is asserted, and not the wider system" (datasheet
§3.7.5): the boot ROM and the startup then run again with the clocks,
the PLL, the SIO and the blocks as the program left them (its guard
self-test did not come back from such a reset, docs/hw.md §15.2).
`system_reset` does what the pico-sdk's `watchdog_reboot(0, 0, 0)` does:
`WATCHDOG_CTRL` 0, `WATCHDOG_SCRATCH4` 0 (a regular boot, no boot vector),
`PSM_WDSEL` = 0x01FFFFF3 (every stage of the power-on state machine but
ROSC and XOSC, pico-sdk `hardware/regs/psm.h`), then `CTRL.TRIGGER`: the
PSM's sequence from the clocks on runs again (datasheet §7.4), which is
not a chip-level reset, so the watchdog's scratch registers (§12.9.5) and
SRAM's content (the trap word) survive it. The RP2040, whose
`system_reset` is not stated, keeps AIRCR (its SYSRESETREQ is not checked
on a board); the RISC-V core section resets through `RESET` (§24.4),
which writes `TRIGGER` alone, without `PSM_WDSEL` (open: to check on a
board, docs/sim_rp2.md §7.2).

## 21. The priority executors' interrupts: `EXECUTORS` (task 35)

`EXECUTORS: [Executor; N]` (`hal.device.Executor { level, vector,
priority }`, N at most `MF_MAX_EXECUTORS` = 2) names the software
interrupt each priority executor runs in (docs/exec.md §15.2), the high
one first, then the mid one: `level` is `"high"`, `"mid"` in that order;
`vector` a VECTORS name the program can pend, PendSV (exception 14) or
an external interrupt (which the startup also enables); `priority` the
NVIC priority byte the startup gives it, nonzero (the device interrupts
keep 0, above every executor), its low `8 - CORTEX.prio_bits` bits 0, the
mid one's below the high one's, and the two vectors distinct. The
manifest pass reads it into `manifest.executors` (the vector's number)
after CORTEX, which it needs; `--manifest` prints it under `executors`.
The RP2040 and the RP2350: high in `PENDSV` at 0x40, mid in
`SPARE_IRQ_0` at 0x80 — the RP2040's NVIC lines 26..31, which no
peripheral drives (the pico-sdk's user IRQs), are named `SPARE_IRQ_0..5`
in its VECTORS as the RP2350's datasheet names its own (lines 46..51).
`exec.event`'s `exec_ceiling()` reads `EXECUTORS[0].priority` in the Arm
family's file. A part without EXECUTORS (every AVR part) has one level:
`#[executor(priority = …)]` is an error there.

| error | at |
|---|---|
| `EXECUTORS is the priority executors' software interrupts, [Executor; N]` | the constant |
| `EXECUTORS needs CORTEX: …` | the constant |
| `EXECUTORS lists N executors; there are at most MF_MAX_EXECUTORS = 2 …` | the constant |
| `EXECUTORS[K] is the L executor's, not 'X': high first, then mid` | the constant |
| `EXECUTORS: the L executor's vector 'V' is no vector the program can pend: …` | the constant |
| `EXECUTORS: the L executor's priority 0xPP is not one the NVIC's B priority bits give, …` | the constant |
| `EXECUTORS: the mid executor's priority … is not below the high one's …`, `… share the vector …` | the constant |

## 22. The cores (task 36)

What a part with more than one core gives core blocks (docs/cores.md):

- `CAPS.cores` (§17): how many cores run Gyr programs; a core block's
  number lies below it. A module of the standard library that needs two
  cores says `pub const REQUIRES: Str = "cores"` (docs/dma.md §7): a
  count capability is had when it is more than one (`src/modreq.c`).
- `CORTEX.stacks[N]` (§16): core N's initial MSP, the top of its stack;
  core 0's stack ends at core 1's top (docs/stack.md §10.4).
- `CORTEX.launch` names the start method (`"sio-fifo"`), and the manifest
  implements it as `pub fn core_launch(vectors: u32, sp: u32, entry:
  u32)`: the startup calls it once per core block with the vector table,
  the core's stack top and its entry (docs/cores.md §6). The RP2040's and
  the RP2350's run the boot ROM's FIFO handshake (datasheet §2.8.2) with
  `hal.cpu`'s `sev` and `wfe`.
- `SHARED: [Str; N]`: the regions of MEMORY every core reaches, where a
  `shared` static may live (`mf_region.shared`; a name that is no
  writable region of MEMORY is an error at the constant). Both parts:
  `["sram"]`.
- `fn fifo_irq_on()`, `fn fifo_irq_off()` (`#[isr_safe]`): the program's
  core's SIO FIFO interrupt on and off at that core's NVIC, for `sync.wake`
  (docs/cores.md §5): `NVIC_ISER.sio_irq_proc0` (core 1's program:
  `sio_irq_proc1`, by `hal.cpu.core_number()`) on the RP2040,
  `NVIC_ISER.sio_irq_fifo` on the RP2350, whose NVIC is each core's. The RP2350's interrupt 25 (the datasheet's SIO_IRQ_FIFO,
  each core's own) is named `SIO_IRQ_PROC0` in its VECTORS (and its Wake
  constant), as the RP2040's line of core 0 is, so `sync.wake` binds it by
  one name (as TIMER0's interrupts carry the RP2040's names, §20).

These are at the end of each manifest file (`use hal.cpu` with them).

## 23. A line per core: `CORE_VECTORS`, `CORE_NUMBER`, and the per-core hooks

What lets a core block's program run an executor and take interrupts of
its own (docs/cores.md §2), described by what each thing does:

- `CORE_VECTORS: [CoreVector; N]` (`hal.device.CoreVector { vector,
  core1 }`, at most `MF_MAX_CORE_VECTORS` = 8): the lines of which each
  core has one of its own. A library's `#[isr(V)]` handler that core 1's
  program binds is bound at `core1` where V is a row's `vector`, else at V
  itself; and `hal.cpu.bound(V)` in that program asks for `core1`. Each
  name an external interrupt of VECTORS, no line twice (errors at the
  constant: `CORE_VECTORS[i]: 'X' is no external interrupt of VECTORS`,
  `CORE_VECTORS names a line twice`). The RP2040: `TIMER_IRQ_0` →
  `TIMER_IRQ_3` (TIMER's alarm 3 is core 1's executor's; alarm 0 core 0's,
  1 and 2 the cpu engine's isr mode) and `SIO_IRQ_PROC0` →
  `SIO_IRQ_PROC1`; the RP2350: `TIMER_IRQ_0` → `TIMER_IRQ_3` (its SIO FIFO
  interrupt is one line each core's NVIC has, as is IO_IRQ_BANK0).
  `gyr check --manifest` prints them (`core vectors`).
- `CORE_NUMBER: u32`: the address where a core reads its own number (SIO
  CPUID, 0xD0000000, on both parts). A vector both programs bind leads to
  a stub of the backend that reads it and goes on to that core's handler
  (docs/thumb.md §16.2); without it such a program is refused (`vector V
  has a handler in two programs, and the P's manifest gives no
  CORE_NUMBER …`).
- The hooks that touch a per-core line choose it with `if
  cpu.core_number() == 0 { … } else { … }`, which the lowering folds
  (docs/cores.md §2): `exec_clock`, `exec_alarm`, `exec_alarm_ack` (the
  full executor), `exec_tick`, `tick_start`, `exec_tick_ack`,
  `tick_armed` (the micro one) on alarm 0 or alarm 3, `fifo_irq_on`/`off`
  (§22), and the HAL's pin interrupts (`hal.pcint`'s PROCn_INTEn,
  `hal.gpio.edge`'s PROCn_INTSn). A program without core blocks gets the
  code it got before: every size is unchanged.

## 24. A RISC-V part: `RISCV` (Phase 3 tasks 48 and 56)

A part whose `DEVICE.arch` is `Arch.Rv32` (a 32-bit RISC-V core)
declares `RISCV: hal.device.Riscv` instead of `CORTEX`, the core the image
starts on (a part whose cores differ adds `CORES`, §25). Its registers and
memories share one 32-bit bus, as a Cortex-M part's (§16): `MEMORY`,
`BLOCKS`, `ATOMIC`, `ALIASES`, `regs.gyr` and the HAL's hooks are read the
same way. The RV32 backend (docs/rv32.md) and the simulator's machine
(§24.5, docs/sim_esp.md §2) read these facts, and no part is named in
`src/`. One block of `src/manifest.c` reads every fact of this section,
§25 and §26 (`read_riscv`, `read_rvhal`, `read_mirrors`, `read_cores`,
`read_power`, `read_radio`, and the dump's `print_riscv`, `print_power`),
into the structures `src/manifest.h` keeps together (`mf_isa`,
`mf_riscv`, `mf_rvhal`, `mf_core`).

Two kinds of RISC-V part are in the tree: the RV32 backend's test parts
(§24.4), which state no family and use the RP2 family's peripherals and
the Arm HAL files behind `IRQ_ENABLES` and `RESET`; and the ESP32-C3 and
ESP32-C6, which state `FAMILY = "esp"` (§19) and have peripherals,
interrupt matrix and HAL files of their own (§24.3, §24.6).

`RISCV: Riscv` (`hal.device.Riscv`), the core the image starts on:

| field | meaning |
|---|---|
| `isa` | `rv32`, `i` or `e`, then `m`, `a`, `c` in that order (any of them), then `_zba_zbb_zbs_zbkb` (all four or none): `"rv32imc"` on the C3, `"rv32imac"` on the C6 |
| `atomics` | `"masked"`: `Atomic<T>` masks interrupts around a read-modify-write (a part without A, one core); `"native"`: lr.w/sc.w and the AMOs, which needs `a` |
| `irqc` | the interrupt controller: `"c3"` the ESP32-C3's interrupt matrix (§24.3), `"xh3irq"` Hazard3's, `"none"` |
| `lines` | the CPU interrupt lines the controller maps sources to (31 on both parts; at most 31, mcause's); 0 where the sources are the lines |
| `vector_align` | what mtvec's base is aligned to, a power of two ≥ 4 (256 on the C3: its table is vectored, 4 bytes a line) |
| `boot` | where the core enters the image: an even address in an executable region (0x42000020, the first instruction of the flash-mapped code, which the application image's header names as its entry, docs/esp.md §2) |
| `stack` | the initial sp: a 16-byte aligned top of a RAM region (0x3FCDE710 on the C3, under the ROM's own data, which ROM functions a radio blob calls still use: soc.h's `SOC_ROM_STACK_START`) |
| `timing` | the simulator's cycle table, `"c3"` or `"hazard3"` (docs/sim_rv32.md §3.3) |

**The vector table.** `VECTORS[0]` of a RISC-V part is `"RESET"`, and
`VECTORS[1 + n]` names interrupt source n of its controller: this one
rule is what the backend, the simulator and the HAL all read.
`#[isr(NAME)]` binds source n (docs/rv32.md §4: the trap entry finds the
handler of source n); a block's `irq` parameter is a source's number; the
simulator's machine names its source n by `VECTORS[1 + n]` (§24.5). The
test parts' sources are the RP2040's interrupts (`VECTORS[1 + n]` is its
interrupt n); the C3's are its 62 peripheral sources, from ESP-IDF's
`soc/interrupts.h` without the `ETS_` and `_INTR_SOURCE`.

`--manifest` prints `riscv`: the ISA with its registers and atomics, the
controller with its sources and lines, mtvec's alignment, boot, stack and
timing, the matrix (§24.3), and §24.4's items.

| error (at the constant) | when |
|---|---|
| `P is an Rv32 part, which declares RISCV: Riscv, its core's facts …` | at DEVICE: no RISCV |
| `RISCV is the device's RISC-V core, a Riscv`, `P declares RISCV, and its arch is A, no RISC-V` | |
| `RISCV.isa "X" is no ISA string: …` | the order, the letters, the Zb* group |
| `RISCV.atomics is "masked" or "native", not "X"`, `… is "native", and X has no A extension: write "masked" …` | |
| `RISCV.irqc is "c3", "xh3irq" or "none", not "X"`, `RISCV.timing is "c3" or "hazard3", not "X"` | |
| `RISCV.vector_align N is no power of two of at least 4`, `RISCV.lines is N; mcause numbers at most 31 CPU interrupt lines` | |
| `RISCV.boot 0x… is no even address in an executable region of MEMORY`, `RISCV.stack 0x… is no 16-byte aligned stack top in a RAM region of MEMORY` | |
| `VECTORS[0] of a RISC-V part is "RESET"; VECTORS[1 + n] is interrupt source n` | |

### 24.1 The ISA string

`rv32`, then `i` (32 registers) or `e` (16), then of the letters `m`,
`a`, `c` those the core has, in that order, then the bit manipulation
extensions `_zba_zbb_zbs_zbkb`, which come together (Hazard3 has all four;
no Phase 3 part has some of them). F and D are no part's.

### 24.2 MIRRORS

`MIRRORS: [Mirror; N]` (`hal.device.Mirror { region, of }`): region
`region` of MEMORY is region `of`'s bytes again at its own address, of
the same size. The C3's flash is seen through the cache's MMU in two
windows, `irom` (0x42000000, to execute) and `drom` (0x3C000000, to
read), 64 KB pages mapped from the image's start, so an image byte at
offset X is at irom + X and drom + X: `drom` mirrors `irom`. Its SRAM is
on both buses: `iram` (0x40380000) mirrors `dram` (0x3FC80000). A mirror
keeps its own access, cost and cache. `--manifest` prints `, the bytes of
R` after a mirror's region. Errors at the constant: `MIRRORS names 'X',
which is no region of MEMORY`, `MIRRORS: 'A' is the bytes of 'B' again,
and a region is no mirror of itself` / `… it is a mirror already` / `…
that region is itself a mirror: name the one that holds the bytes`,
`MIRRORS: 'A' has N bytes and 'B' M; a mirror is as large as what it
mirrors`.

### 24.3 IRQ_MATRIX

`IRQ_MATRIX: IrqMatrix` (`hal.device.IrqMatrix { map, enable, kind,
clear, priority, threshold }`), on a part whose RISCV.irqc is `"c3"`: the
interrupt matrix's registers by what they do, for the startup that routes
every source the program binds to a CPU line. Source n's map register is
at `map + 4 n` and takes the line; line l's priority is at `priority + 4
l`; `enable`, `kind` (1: edge) and `clear` (an edge's) have a bit a line;
`threshold` masks the lines below it. Each is a word in the I/O space.
The C3: map 0x600C2000, enable 0x600C2104, kind 0x600C2108, clear
0x600C210C, priority 0x600C2114, threshold 0x600C2194 (INTERRUPT_CORE0);
the C6 keeps the map in INTMTX (0x60010000) and the rest in PLIC MX
(0x20001000). `--manifest` prints `matrix: …`. Errors at the constant:
`IRQ_MATRIX is the interrupt matrix's registers, an IrqMatrix, of a part
whose RISCV.irqc is "c3"`, `IRQ_MATRIX.F 0x… is no word in the I/O space
of P`.

The RV32 backend's startup writes these registers for every source the
program binds, each to a line of its own (docs/rv32.md §4.1).

### 24.4 The Arm family's HAL on a RISC-V part: `IRQ_ENABLES`, `RESET`

A RISC-V part whose peripherals are the RP2 family's (the RP2350's
Hazard3 cores, task 49, and the test parts below) uses the HAL's Arm files
(§19: the family of an `Rv32` part is `arm` unless its manifest states
another). Two optional items carry what those files assume of a Cortex-M
core:

- `IRQ_ENABLES: IrqEnables { set, clear }` (`"xh3irq"` only): the HAL
  enables external interrupt n with a store of its bit to `set + 4 (n /
  32)` and disables it at `clear + …`, where an NVIC's ISER and ICER are;
  the backend turns each such store into the controller's own enables
  (Xh3irq's `meiea`, docs/rv32.md §4).
- `RESET: Reset { reg, value }`: how the part resets itself, a store of
  `value` to `reg` (a word in the I/O space): `hal.cpu.restart` and the
  trap handler (docs/rv32.md §7). Without it `hal.cpu.restart` is an
  error and a trap stops in a loop. Every RISC-V part may state it: the
  ESP32-C3's is RTC_CNTL_OPTIONS0's sw_sys_rst (0x80000000 to 0x60008000),
  the C6's LP_AON_SYS_CFG's hpsys_sw_reset (0x80000000 to 0x600B1034), the
  system resets ESP-IDF's `esp_rom_software_reset_system()` writes; their
  blocks are `espregs` with the parameters `reset` and `reset_mask`
  (docs/sim_esp.md §9), so the simulator resets the machine at the store.

`EXECUTORS` of such a part is read and not checked: the full executor's
clock names it, and the RV32 backend builds no priority executor yet.

**The test parts** of the RV32 backend (`std/hal/devices/rv32full`,
`rv32noa`, `rv32e`): three generic parts, no chip, in the shapes the plan
names, each a `core.gyr` (DEVICE, CAPS, RISCV, IRQ_ENABLES, RESET, MEMORY)
and the RP2040's peripherals behind it (`periph.gyr`, the RP2040's
manifest less the Cortex-M core, the boot ROM and the second stages, with
its vector table renumbered as above; `regs.gyr` is the RP2040's, both
shared by symbolic links):

| part | ISA | atomics | timing | flash, RAM | CAPS |
|---|---|---|---|---|---|
| `rv32full` | `rv32imac_zba_zbb_zbs_zbkb` (Hazard3's) | native | hazard3, the XIP cache's 48-cycle miss | 2 MB, 264 KB | datastacks, dma, PIO |
| `rv32noa` | `rv32imc` (the ESP32-C3's core) | masked | c3, zero-wait flash | 2 MB, 264 KB | datastacks, dma, PIO, exact timing |
| `rv32e` | `rv32ec` (the CH32V003's) | masked | hazard3, zero-wait flash | 16 KB, 2 KB | none: the micro executor |

### 24.5 The simulator's machine

`gyr sim PROG.gyr --target PART` (and `gyr sim IMAGE --target PART`)
builds the Cortex-M simulator's machine from a RISC-V part's manifest,
with the one builder every bus part has (`cm_machine_from_manifest` in
`src/driver.c`): every core an RV32 core with the flags of its ISA
(`RV_E`, `RV_NO_A` without `a`, `RV_NO_M` without `m`, `RV_ZB`), the
controller and the cycle table of `RISCV`, `VECTORS[1 + n]` as source
n's name (the first `CM_MAX_IRQS` = 64 sources; the C6's others are not
modelled), `RISCV.boot` as the reset address, and the memory map, blocks
and pins as for a Cortex-M part (docs/sim_rp2.md §2), each region with
its mirror (§24.2). The cores are `CAPS.cores`, except on a part with
`CORES`, whose machine has the core its image starts on (a loaded core
joins with task 59). A part whose `RISCV.irqc` is `"c3"` needs an
`intmatrix` among its BLOCKS (`the P's RISCV.irqc is "c3", and its
BLOCKS have no intmatrix`). The ESP parts' models are docs/sim_esp.md's.

### 24.6 The ESP family's HAL files

What `gyr check` accepts for an ESP32-C3 program, by module (the ESP
family's own files, §19; everything else is the Arm family's or the
common one):

| module | file | what |
|---|---|---|
| `hal.gpio` | `std/hal/gpio/gpio.esp.gyr` | gpio.gyr's interface on the GPIO matrix and IO MUX: `pin`, `output`, `input(pull)`, `set_high`, `set_low`, `toggle` (a read of GPIO_OUT, then W1TS or W1TC: no xor register), `is_high`, `release`, `close`, `edge` (a wait on the source GPIO, task 56); `iomux`, `matrix`, `out_sel`, `pad` for the other modules |
| `hal.gpio.edge` | `std/hal/gpio/edge/edge.esp.gyr` | `#[isr(GPIO)]`: GPIO_STATUS acknowledged, a change recorded, or each pin's waiter woken on the full executor |
| `hal.pcint` | `std/hal/pcint/pcint.esp.gyr` | `enable(input, edge)`: GPIO_PINn's int_type (1 rising, 2 falling, 3 either, 4 low) and int_ena's CPU bit |
| `hal.uart` | `std/hal/uart/uart.esp.gyr` | UART0 as `UartTx` (`tx<baud>(pin)`, signal 6 through the matrix) and `UartRx` (`rx<baud>(pin)`); the clock and its divisor from the manifest's `uart0_clock` and `UART0_SCLK_HZ` (80 MHz on both parts); the receiver sleeps: an empty FIFO turns on rxfifo_full over a threshold of 0 and waits (`hal.uart.irq`, `irq.esp.gyr`: `#[isr(UART0)]`) |
| `hal.usbjtag` | `std/hal/usbjtag/usbjtag.esp.gyr` | the USB-Serial-JTAG as `UartTx` (`tx()`: no pin, no baud; each byte flushed, as a deferred log record has no end the port could see; a byte waits for room at most about a millisecond and is dropped, and once one is dropped the next do not wait until the host takes a packet again) and `UartRx` (`rx()`); a logger on it names the console in the log table (docs/fmt.md §5); `connected()` (an SOF since the last look), `wait_host(max, settle)` and `wait_sent(tx, max)` for a console that leaves the bus while the part sleeps (docs/power.md §2.1) |
| `hal.i2c` | `std/hal/i2c/i2c.esp.gyr` | I2C0 as `I2cBus` (`i2c(sda, scl)`, 100 kHz, open drain through the matrix, the clock from the manifest's `i2c0_clock`, the signals `I2C0_SCL_SIGNAL`, `I2C0_SDA_SIGNAL` and `i2c0_inputs`): a transaction is one command list, a longer one pieces ended by END; a NACK (after the stop the master sends by itself), a timeout or a lost arbitration is `Err(Nack)` |
| `hal.timer.tick` | `std/hal/timer/tick/tick.esp.gyr` | the micro executor's tick and the full executor's alarm: `#[isr(SYSTIMER_TARGET0)]` |
| `exec.micro` | `std/exec/micro/micro.esp.gyr` | micro.arm.gyr's loop on `SYSTIMER_TARGET0` |
| `exec.full` | `std/exec/full/start.esp.gyr` | start.arm.gyr's on `SYSTIMER_TARGET0` |
| `exec.event` | `std/exec/event/clock.esp.gyr` | clock.arm.gyr's, with one executor level (`exec_ceiling` 0: no EXECUTORS on an ESP part) |
| `hal.power` | `std/hal/power/power.esp.gyr` | sleep (DeepSleep typed `never`, docs/power.md §2), `wake_after`, `wake_cause`, `wake`, `reset` on the manifests' `deep_sleep`, `rtc_alarm`, `wake_source`, `core_wake` (task 59) |
| `hal.lp` | `std/hal/lp/lp.esp.gyr` | the C6's LP I2C master and LP pins, for its LP core's program (docs/cores.md §11, task 59) |
| `sync` | `std/sync/sync.esp.gyr` | Spsc between the C6's cores, a ring without lock or doorbell (docs/cores.md §11, task 59) |

The manifest's hooks they rest on: `clock_init` (the watchdogs off, the
CPU to DEVICE.clock), `exec_tick`, `tick_start`, `exec_tick_ack`,
`tick_us`, `tick_armed`, `exec_clock`, `exec_now`, `exec_alarm`,
`exec_alarm_ack` on SYSTIMER's unit 0 and comparator 0 (sixteen 16 MHz
ticks a microsecond), and (task 56) what differs between the two parts'
UART0 and I2C0: `uart0_clock` (the C3's SYSTEM enables and UART0_CLK_CONF;
the C6's PCR_UART0_CONF and PCR_UART0_SCLK_CONF with PLL_F80M), `UART0_SCLK_HZ`,
`uart0_update` (nothing; the C6's REG_UPDATE), `IN_SEL_ON` (FUNCn_IN_SEL_CFG's
sel: bit 6, the C6's bit 7), `i2c0_clock` (the C6's PCR_I2C0_CONF and
PCR_I2C_SCLK_CONF), `I2C0_SCL_SIGNAL`/`I2C0_SDA_SIGNAL` (53/54, the C6's
45/46) and `i2c0_inputs`. So every module above checks and runs on both
machines. Tests: `test/esp/hal/`, `test/esp/sim/`.

### 24.7 regs.gyr from Espressif's SVD

`std/hal/devices/esp32c3/regs.gyr` and `…/esp32c6/regs.gyr` are generated
by `tools/svd2gyr` (§16.4) from Espressif's SVD files (github.com/
espressif/svd, the commit, licence and hash in each file's header), for
the peripherals each header lists. The ESP SVDs describe register and
field arrays with `dim`, `dimIncrement` and `dimIndex`; svd2gyr expands
an array into a `reg` per element (and a field per element), the index
(dimIndex's `a-b` counted, or its comma list's words, or 0 .. dim − 1) in
place of the name's `%s` or `[%s]`: `GPIO_FUNC%s_OUT_SEL_CFG` is
`GPIO_FUNC0_OUT_SEL_CFG` … `GPIO_FUNC21_OUT_SEL_CFG`. Arrays of
peripherals and clusters are still refused. Tested by `test/svd2gyr.sh`
(`test/tools/dim.svd`, `baddim.svd`).

### 24.8 The console: `CONSOLE`

`CONSOLE: Str` names the part's default console, where its deferred log
goes when nothing else says: `"usb-serial-jtag"` on both ESP parts (a
board needs nothing but its USB cable). A logger on hal.usbjtag's port
writes `console usb-serial-jtag` into the log table (docs/fmt.md §5);
`gyr sim` decodes the host's bytes (docs/sim_esp.md §8), and `gyr flash
--monitor` reads the CDC port with no baud to give.

### 24.9 The RV32 backend on the ESP parts

The RV32 backend (docs/rv32.md) builds for the ESP32-C3's and the
ESP32-C6's manifests as for any RISC-V part: the ISA string picks the
instructions (RV32IMC with masked atomics on the C3, RV32IMAC on the
C6), the image starts at `RISCV.boot` in the cache's instruction window
with sp at `RISCV.stack`, and `gyr sim PROG.gyr --target esp32c3` runs it
on the part's machine (§24.5). Since Phase 3 task 56:

- `#[isr(NAME)]` binds a source, which the startup routes to a CPU line
  through IRQ_MATRIX (§24.3, docs/rv32.md §4.1): the micro and the full
  executor run on SYSTIMER_TARGET0, `hal.uart`'s receiver and
  `hal.gpio`'s `edge` sleep on UART0 and GPIO;
- the flash data is read through `drom`, `#[ram]` code runs from `iram`
  (docs/rv32.md §2.1);
- `RESET` makes `hal.cpu.restart` and a trap's end a system reset
  (§24.4);
- `gyr build` writes the application image beside the HEX file and
  `gyr flash` of a project with `src/main.gyr` flashes it with the
  bootloader and the partition table (docs/esp.md §12); `gyr sim APP.bin
  --target esp32c3` boots an application image (docs/sim_esp.md §12);
- on the C6, `gyr size`, `gyr stack` and `gyr timing` print a line
  per core (docs/rv32.md §11).

Since task 59 a core block of the C6's LP core (§25, §25.1) is an image
of its own, embedded in the HP image and started by `core.lp.start()`
(docs/cores.md §11, docs/rv32.md §16; `test/esp/backend/c6_core.gyr`, a
block never started).

### 24.10 A second core section: the RP2350's Hazard3 cores (task 49)

A part whose silicon starts either of two kinds of core (the RP2350:
two Cortex-M33s or two Hazard3s, chosen by the IMAGE_DEF the boot ROM
finds, datasheet §5.9.3) has one manifest with a **core section per
architecture**. Its directory holds the files every program of the part
loads (`manifest.gyr`: the memory map, the blocks, the pins, the clock
tree, the HAL's hooks; `regs.gyr`) and a file per core section: `core.gyr`
for the default one, `core.riscv.gyr` for the RISC-V one. `[target] arch
= "riscv"` in gyr.toml (`"arm"` names the default) or, on the command
line, `--target PART-riscv` selects it: the module loader loads every
`NAME.riscv.gyr` of the program's modules in place of the `NAME.gyr` beside
it (`src/module.c`, `arch_wanted`; the program's `arch`, `deps_opts.arch`)
and skips them otherwise. The arch is read before anything is loaded from
`--target`, and from gyr.toml after the first load, which loads the
program again when it differs (`front_end` in `src/driver.c`). The
manifest pass checks the choice against what it read: `[target] arch is
"riscv", and the P's manifest describes a core of arch A (it has no
NAME.riscv.gyr beside its files, …)`, and the same for `"arm"` on a part
whose DEVICE is no Arm one. `[target] arch` is `"arm"` or `"riscv"`, else
an error at the value.

`std/hal/devices/rp2350/core.riscv.gyr` (DEVICE.name `"rp2350-riscv"`, the
name the command line gives it, so tools and messages tell the two
apart):

| item | what it says |
|---|---|
| `DEVICE` | `Arch.Rv32`; the RP2350's clocks, memories and I/O space |
| `CAPS` | core.gyr's less `fpu32`: the Hazard3 cores have no FPU |
| `RISCV` | `rv32imac_zba_zbb_zbs_zbkb`, atomics native, `xh3irq`, mtvec aligned to 4, boot 0x10000000, stack 0x20082000 (SCRATCH_Y's top, core.gyr's CORTEX.stacks[0]), timing `hazard3` |
| `LAUNCH` | `Launch { method: "sio-fifo", stacks: [0x20082000, 0x20081000] }`: below |
| `IRQ_ENABLES`, `RESET` | the NVIC's ISER and ICER words (§24.4); the watchdog's CTRL.TRIGGER through its set alias, 0x400DA000 ← 0x80000000 |
| `VECTORS` | `"RESET"` and the 52 interrupts of datasheet §3.2 by core.gyr's names: source n is VECTORS[1 + n], core.gyr's VECTORS[15 + n] |
| `EXECUTORS` | SPARE_IRQ_1 and SPARE_IRQ_0, read and not checked (§24.4) |
| `Wake` constants | after their vectors, as core.gyr's less PENDSV and SYSTICK |
| `IMAGE_DEF` | the start marker, IMAGE_TYPE EXE \| Secure \| RISC-V (EXE_CPU 1, bits 8..10) \| RP2350, an ENTRY_POINT item (0x44, 3 words: the PC RISCV.boot and the sp RISCV.stack), LAST of 4 words, the link, the end marker |
| `UF2` | family 0xE48BFF5A (rp2350-riscv), Board-ID and drive RP2350 |

What it leaves out: `CORTEX`, `SWD` (a probe flashes and debugs the
Arm cores; docs/flash.md §10 is not extended to the RISC-V debug module)
and `PROTECT` (§28: core.gyr's is the M33s' MPU; the Hazard3 cores' PMP is
not described yet);
its `fn rom_bootsel()` returns at once, as on a part whose ROM lacks the
function (the RV32 backend makes no boot ROM calls, docs/rv32.md §10), so
`hal.power.bootsel()` does not reboot into USB boot on the Hazard3 cores. Everything else —
the SIO, GPIO, TIMER0, UART0/1, the PIO blocks, DMA, the clock tree,
CORE_VECTORS and CORE_NUMBER, the HAL's hooks — is manifest.gyr's, the
same text for both core sections: the Hazard3 cores see the bus as the
M33s do (datasheet §3.8), their Xh3irq has the same 52 interrupts in the
same order, and the HAL's NVIC writes become Xh3irq's through
IRQ_ENABLES.

**`LAUNCH`** (`hal.device.Launch { method, stacks }`, read by
`read_launch` into `manifest.rvlaunch`): what CORTEX.launch and
CORTEX.stacks say of a Cortex-M part, for a RISC-V part with more than
one core: the start method (`"sio-fifo"`, which the manifest implements
as `fn core_launch`, docs/cores.md §6) and each core's initial sp, core
0's first. A core block on a RISC-V part needs it (`the P's manifest
gives core N no start method (LAUNCH, …)`, `… no stack …`). The checks:
`LAUNCH is a RISC-V part's start method and its cores' stacks, a Launch,
beside RISCV …`, `LAUNCH.method is "sio-fifo", not "X"`, `LAUNCH.stacks[k]
0x… is no 16-byte aligned stack top in a RAM region of MEMORY`,
`LAUNCH.stacks[0] 0x… is core 0's, which RISCV.stack says is 0x…`,
`LAUNCH.stacks gives N stacks for the M cores of CAPS.cores`, and at most
`MF_MAX_STACKS` = 4. `--manifest` prints it under `riscv` (`launch`,
`stacks`).

**IMAGE_DEF on a RISC-V part** (§20.2): the RV32 backend puts the block
right after `__reset` (docs/rv32.md §2); `IMAGE_DEF needs CORTEX or
RISCV`. On RISC-V the boot ROM's default entry is not the vector table's,
so the block carries ENTRY_POINT. **CORE_VECTORS** (§23) names external
interrupts from VECTORS[1] on a RISC-V part (VECTORS[15] on a Cortex-M
one).

**The tools.** `gyr device list` lists the core section as a part of its
own (`rp2350-riscv`); `gyr flash` finds a UF2 file's part among both
core sections by its family, and copies to the same RP2350 drive
(docs/flash.md §9.2); `gyr sim` builds the machine of the core section
(two Hazard3 cores on the RP2350's blocks, §24.5) and boots it through
the IMAGE_DEF (docs/sim_rp2.md §2.2).

## 25. Cores that differ: `CORES`

`CORES: [Core; N]` (`hal.device.Core`, N = CAPS.cores, at most
`MF_MAX_CORES` = 4) describes each core of a part whose cores are not
alike, the one the image starts on first; doc.pdf's `core lp { isa
rv32imac, clock 20.mhz(), ram lp_sram, reaches [lp_sram], boot
loaded_by(hp) via PMU, preset tier0 }`:

| field | meaning |
|---|---|
| `name` | an identifier, as `core NAME { }` writes it: `"hp"`, `"lp"` |
| `isa`, `atomics` | as RISCV's (§24, §24.1); the first core's ISA is RISCV's |
| `clock` | the core's own clock |
| `ram`, `code` | the regions of MEMORY its data and stack live in (writable) and its code runs from (executable) |
| `reaches` | every region of MEMORY it can address, its ram and code among them |
| `vectors` | where its vector table goes; 0: where its program puts it |
| `boot` | `"reset"`, or `"loaded_by(NAME)"`: core NAME, which starts at reset and reaches `code`, copies the core's image there and starts it |
| `via` | what starts a loaded core (`"PMU"`); `""` for a reset core |
| `tier` | the tier preset its program is compiled under (docs/deps.md §7), 0 to 3, at most the part's |
| `exec` | the executor of its `async fn main` when nothing else says (`Exec.Micro`, `Exec.Full`) |
| `peripherals` | the blocks of BLOCKS only this core may claim (no block given to two cores; at most `MF_MAX_CORE_PERIPHS` = 8) |

The ESP32-C6: `hp`, RV32IMAC at 160 MHz, ram `hp_sram`, code `flash`,
reaches `hp_sram`, `flash` and `lp_sram`, reset, tier 2, the full
executor; `lp`, RV32IMAC at 20 MHz, ram and code `lp_sram`, reaches
`lp_sram`, vectors 0x50000000, loaded by hp via PMU, tier 0, the micro
executor, peripherals `LP_TIMER`, `LP_UART`, `LP_I2C0`, `LP_IO`. Its
SHARED is `lp_sram` (docs/cores.md §3). `--manifest` prints `cores` and
`shared`; `gyr device list` a line per core (§18).

What it changes for a program (docs/cores.md §1, §2): the core blocks are
named by the cores' names (`core lp { … }`, core 1 of the image), a
number is refused; `[core.lp]` in gyr.toml and `--exec lp=…` name the
block; and a core's default executor is its section's `exec` before the
image's. The driver reads the names and executors from the manifest's
tree before anything is resolved (`device_core_names` in `src/driver.c`,
`cores_set_names` and `cores_number` in `src/cores.c`). What a loaded
core's image is and how `core.lp.start()` loads it are task 59's.

| error (at the constant) | when |
|---|---|
| `CORES is the part's cores, each on its own, [Core; N]` | |
| `CORES lists N cores; a part has 1 to MF_MAX_CORES = 4`, `CORES lists N cores, and CAPS.cores is M` | |
| `CORES[i] is named "X"; a core's name is an identifier …`, `CORES names two cores 'X'` | |
| `CORES: core X's isa "…" is no ISA string: …`, `CORES: core X has no clock` | |
| `CORES: core X's ram 'R' is no writable region of MEMORY`, `… code 'R' is no executable region …`, `CORES: core X reaches 'R', which is no region of MEMORY`, `CORES: core X does not reach its own ram 'R' …` | |
| `CORES: core X's tier is N; the presets are 0 to 3`, `CORES: core X is compiled under tier N, and the P is tier M by its CAPS` | |
| `CORES: core X's peripheral 'B' is no block of BLOCKS`, `CORES: the block 'B' is given to two cores …` | |
| `CORES: core X starts at reset, so nothing starts it: its via is "", not "V"`, `CORES: core X's boot is "reset" or "loaded_by(NAME)" with another core's name, not "…"`, `CORES: core X is the first, the one the image starts on: its boot is "reset"`, `CORES: core X is loaded by core Y, which does not start at reset`, `CORES: core X is loaded by core Y; via says what starts it ("PMU")`, `CORES: core Y loads core X, and does not reach its code region 'R'` | |
| `CORES: core X, the first, is I, and RISCV, the core the image starts on, is J` | |

### 25.1 A loaded core: `LOADED_CORES`, `CORE_NAME` (task 59)

`LOADED_CORES: [LoadedCore; N]` (`hal.device.LoadedCore { name, entry,
line, status, sources }`) gives each core another core loads what its
image and the simulator need beyond its CORES section (docs/cores.md §11,
docs/rv32.md §16, docs/sim_esp.md §15.4): `entry`, where the core starts
when its loader starts it (a word of its code region, at or above its
`vectors`; the RV32 backend's image puts its startup at `vectors +
0x80`); `line`, its one interrupt line, the mcause its peripherals share
(16 to 31); `status`, the register whose bit k says that source k asks
for it; `sources`, bit k's source by its name in VECTORS (`""` for a bit
VECTORS names no source of). The ESP32-C6: `lp`, entry 0x50000080, line
30, status 0x600B2820 (LPPERI's INTERRUPT_SOURCE), sources `""`
(LP_IO), `LP_I2C`, `LP_UART`, `LP_TIMER`, `""`, `PMU` — ESP-IDF's
order as recalled, unchecked against the TRM. `--manifest` prints `loaded
core lp` with them. Errors at the constant: `LOADED_CORES is what each
loaded core needs beyond CORES, [LoadedCore; N]`, `LOADED_CORES[i] names
'X', which is no core of CORES` (or `a core that starts at reset`, or
`named twice`), `LOADED_CORES[i]: core X starts at 0x…, which is no word
of its code region R above its vectors`, `… line N is no platform
interrupt of mie (16 to 31)`, `… status 0x… is no word in the I/O space
of P`, `… N sources; the status register has 32 bits`, `… source 'S' is
no external interrupt of VECTORS`.

`CORE_NAME: Wake` (one per core, NAME the core's name in capitals) is what
`core.name` stands for outside a core block (docs/cores.md §11): the C6's
`CORE_LP`, the LP core's request as a wake source (the PMU's, vector 14),
and `CORE_HP` (vector 0: it names the HP core for `power.wake`, and wakes
nothing). They are exempt from §10's rule that a Wake is named after its
vector. The C6's `core_start()` starts the loaded core once the
compiler's `core_load` has copied its image (docs/cores.md §11), and its
`core_wake(target)`, `deep_sleep`, `wake_source`, `rtc_alarm` are
hal.power's hooks (docs/power.md §2).

## 26. What a sleep keeps: `POWER`

`POWER: [PowerMode; N]` (`hal.device.PowerMode { mode, keeps,
reset_on_wake }`) says, for the modes of SLEEP (§10) it lists, which
regions of MEMORY keep their bytes and whether waking is a reset;
doc.pdf's `mode DeepSleep { keeps [lp_sram], reset_on_wake, … }`. A mode
POWER does not list keeps everything and goes on after the sleep, as
every Phase 1 and 2 mode does. A region a reset-on-wake mode keeps is a
**kept region** (`mf_region.kept`): where task 59 places the statics that
must survive the sleep, and what its `gyr check` warning checks against.
The C3: LightSleep keeps `dram` and `rtc_sram` and goes on; DeepSleep
keeps `rtc_sram`, and waking is a reset. The C6: LightSleep keeps
`hp_sram` and `lp_sram`; DeepSleep keeps `lp_sram`, and waking is a
reset. `--manifest` prints `power`. Errors at the constant: `POWER is
what the sleep modes keep and whether waking resets, [PowerMode; N]`,
`POWER lists mode 'X', which SLEEP does not list`, `POWER lists mode 'X'
twice`, `POWER: mode X keeps 'R', which is no writable region of MEMORY`.

`WAKE_RESET: WakeReset { reg, mask, value }` (task 59, docs/power.md §3)
says how the startup tells a wake from a reset-on-wake sleep: the boot is
one when the word at `reg`, masked, is `value`; the kept statics are
initialised at every other boot. The C3: RTC_CNTL_RESET_STATE 0x60008038,
mask 0x3F, value 5 (DEEPSLEEP_RESET); the C6: LP_CLKRST_RESET_CAUSE
0x600B0410, mask 0x1F, value 5. `--manifest` prints `a wake when (0x… &
0x…) == N` under `power`. Error at the constant: `WAKE_RESET says how a
RISC-V part's startup tells a wake from a reset-on-wake sleep, a
WakeReset, on a part whose POWER has such a mode`, `WAKE_RESET: reg 0x…
is a word in the I/O space of P, and value 0x… a value of mask 0x…`. The
type checker reads POWER's literal too, for the type `never` of a sleep
that resets (docs/power.md §2); a statics' `in R` may name a kept region
(docs/power.md §4).

Tests (§24-§26): `test/manifest/esp32c3.gyr`, `esp32c6.gyr` (the dumps),
`test/manifest/esp/` (`badrv`, `badisa`, `badisa2`, `badatomic`,
`badpower`, `badcores`, `badboot`, `badboot2`), `test/cores/named/`,
`test/esp/hal/`, `test/esp/backend/` (§24.9), `test/sim/esp/`, and the
RV32 test parts' `test/rv32/` and `test/rv_corpus.sh`.

## 27. Accelerator engines: `ACCEL` (task 65)

`ACCEL: [Accel; N]` (`hal.device.Accel { name, engine }`, at most
`MF_MAX_ACCEL` = 8): the engines of the part's accelerated traits
(docs/accel.md §2). `name` is the trait's name as its module states it
(`ACCEL` of std.crypto.sha256: `"sha256"`, at most 16 bytes), `engine`
the module hal.accel.ENGINE that implements it (at most 32). Errors at the
constant: `ACCEL is the engines of the part's accelerated traits, [Accel;
N]`, `ACCEL[i] names a trait (at most 16 bytes) and its engine …`, `ACCEL
lists two engines for X: a trait has one`, more than `MF_MAX_ACCEL`. The
engine's own constants sit beside it: one `hal.device.Engine { id }` per
engine, claimed as pins are (§7), and what its module needs of the part
(`DREQ_SHA256`, `DMA_SNIFF_EN`: CTRL's `SNIFF_EN`, bit 23 on the RP2040
and 25 on the RP2350).

| part | ACCEL | engine constants | simulator blocks |
|---|---|---|---|
| RP2350 | sha256 → rp2350_sha256, rng → rp2350_trng, crc32 → rp2_sniffer | `SHA256` (0), `TRNG` (1), `SNIFFER` (2) | `sha256` at 0x400F8000 (reset 17, dreq 54), `trng` at 0x400F0000 (reset 25, irq 39), docs/sim_rp2.md §14 |
| RP2040 | crc32 → rp2_sniffer | `SNIFFER` (2) | the DMA's sniffer, docs/sim_rp2.md §13.4 |
| ESP32-C3 | sha256 → esp32c3_sha, aes128 → esp32c3_aes, rng → esp32c3_rng | `SHA_ENGINE` (0), `AES_ENGINE` (1), `RNG_ENGINE` (2) | `espsha` at 0x6003B000 (clk 0x4, rst 0x34), `espaes` at 0x6003A000 (clk 0x2, rst 0x12), APB_CTRL's `rng` 0xB0, docs/sim_esp.md §13 |
| ATtiny85, ATmega328P | none | | |

The C3's engine constants are not `SHA` and `AES`: those are its wake
sources (the interrupt sources' names). The ESP32-C6 shares the SHA and
AES register layout but clocks them through its PCR: it lists no engine
yet (docs/accel.md §10).

## 28. Memory protection: `PROTECT` (Phase 3, task 66)

`PROTECT: Protect` (`hal.device.Protect { kind, regions, granule,
rom_start, rom_size }`) is the part's memory protection unit, which
`[security] mpu = "guard"` programs at startup (docs/security.md):

- `kind`: `"pmsav8"` (ARMv8-M's MPU), `"pmsav6"` (ARMv6-M's), `"pmp"`
  (RISC-V's physical memory protection: OFF, TOR, NA4, NAPOT) or
  `"pmp-napot"` (RISC-V's without TOR, as Hazard3 has it); anything else
  is an error at the constant;
- `regions`: its regions (PMP: entries), 1 to `MF_MAX_PROTECT` = 16;
- `granule`: the bytes a region is aligned to and a guard's size, a
  power of two from 4 to 65536;
- `rom_start`, `rom_size`: a boot ROM the image calls or reads (size 0:
  none), on the granule, which the guards leave readable and executable.

The RP2040: `pmsav6`, 8 regions, granule 256, the 16 KB boot ROM at 0
(each M0+'s MPU, datasheet §2.4.3); the RP2350: `pmsav8`, 8 regions,
granule 32, the 32 KB boot ROM at 0 (each M33's, datasheet §3.7.2.1).
`gyr check --manifest` prints it (`protect`). A part without `PROTECT`
has no guards; `[security] mpu = "guard"` is refused on it, and on a
`pmsav6` part with the reasons of docs/security.md §2, at the value in
gyr.toml. `gyr sim --target` gives an ARMv8-M part's machine the MPU
with `regions` regions (docs/sim_cm.md §5.1), and a RISC-V part's cores
the PMP of `pmp` or `pmp-napot`: `regions` entries and the granule, and
`mtval` written when `RISCV.timing` is `"c3"` (docs/sim_rv32.md §5.1).
The RISC-V test parts (§24.4): `rv32full`, `pmp-napot`, 8 entries, granule
32 (the RP2350's Hazard3 as its datasheet configures it); `rv32noa`,
`pmp`, 16 entries, granule 4 (the ESP32-C3's core); `rv32e` none.

## 29. The eFuse: `EFUSE_TABLE` (Phase 3, task 67)

`EFUSE_TABLE: Efuse` (`hal.device.Efuse { base, size, blocks, fields,
purposes }`) is the part's one-time programmable memory as the host
reads it through the part's ROM loader: what `gyr fuse` decodes and
plans against (docs/esp.md §14). It says nothing about writing it.

- `base`, `size`: the eFuse controller's register window; a block's
  words lie in it.
- `blocks: [EfuseBlock]`, `EfuseBlock { name, addr, words, wr, rd, rs }`:
  in order, block n being the n-th; `addr` the read register of its
  first word, `words` 1 to 8; `wr` the `WR_DIS` bit that write-protects
  it and `rd` the `RD_DIS` bit that read-protects it, -1 for none; `rs`
  whether it is Reed-Solomon coded (written once). At most
  `MF_MAX_EFUSE_BLOCKS` = 16.
- `fields: [EfuseField]`, `EfuseField { name, block, bit, width, kind,
  wr, rd, desc }`: `bit` the first bit within the block, `width` 1 to
  256, inside the block's words; a field wider than 32 bits starts on a
  byte and is whole bytes; `kind` one of `"bool"` (width 1), `"uint"`,
  `"parity"`, `"purpose"`, `"bytes"`, `"mac"` (48 bits) as docs/esp.md
  §14.2 prints them; `wr`, `rd` as for a block, -1 for none; `desc` at
  most 127 bytes. Names are unique. At most `MF_MAX_EFUSE_FIELDS` = 192.
- `purposes: [Str]`: the key purposes by number, `""` for an unassigned
  number; at most 16 (a `purpose` field is 4 bits).

Two fields named `WR_DIS` and `RD_DIS` must exist, in block 0, when any
`wr` or `rd` is not -1, and every `wr` is below `WR_DIS`'s width, every
`rd` below `RD_DIS`'s. Each rule broken is an error at the constant.

The ESP32-C3's is `std/hal/devices/esp32c3/efuse.gyr`, from the sources of
docs/esp.md §14.1 (the fact is not named `EFUSE`: that is the part's
interrupt source of the controller, a `Wake`). `gyr fuse --table`
prints it.

## 30. The mask ROM: `MASK_ROM` (Phase 3, task 60)

`MASK_ROM: MaskRom` (`hal.device.MaskRom { file, sha256, regions }`) is
the part's mask ROM as the simulator loads it (docs/sim_esp.md §14). The
program does not carry it; a program whose link places symbols in the ROM
(`[c] symbols`, docs/link.md §11) calls into it, and `gyr sim` loads it
for that program.

- `file`: the vendor's ELF file of the ROM, a file name (no directory,
  at most `MF_MAX_ROM_FILE` = 47 bytes), which `gyr sim` looks for in
  `vendor/PART/rom/` beside the standard library unless `--rom` names
  another;
- `sha256`: its SHA-256, 64 lower-case hexadecimal digits; a file with
  another digest is refused;
- `regions: [Str]`: the regions of MEMORY its code and constants fill,
  read-only, none a mirror, among MEMORY's first 32 (a mirror of one,
  MIRRORS, is the same bytes and counts too).

Each rule broken is an error at the constant. The machine of the
manifest (§24.5) carries them as its `maskrom` (`gyr sim --target PART
--manifest` prints the line). The ESP32-C3's is Espressif's
`esp32c3_rev3_rom.elf` in `rom0` and `rom1` (vendor/esp32c3/README.md).

## 31. Blocks only the simulator has: `SIM_BLOCKS` (Phase 3, task 62)

`pub const SIM_BLOCKS: [Block; N]`, in BLOCKS' shape (§16), lists blocks
no silicon has: models that stand for a resource of the host, which the
simulator's machine of the part (`cm_machine_from_manifest`, §24.5) gets
after BLOCKS. They are read by `read_blocks` with BLOCKS' checks — in the
I/O space, a cost of at least 1, no overlap with each other or with a
block of BLOCKS, at most `MF_MAX_PARAMS` parameters — each error naming
SIM_BLOCKS (`test/manifest/cm/badsimblocks.gyr`), and `--manifest` prints
them among the blocks. Nothing but the simulator uses them: on a board
the addresses are unmapped. A part's file that declares them also
declares the block's registers and the hooks its HAL module calls, so
that the part's other files do not change.

So far the network device, `netdev`: the RP2350's at 0x5FFF0000 on
SPARE_IRQ_5 (`std/hal/devices/rp2350/simnet.gyr`, which both core
sections load), the ESP32-C3's at 0x60080000 on FROM_CPU_INTR3
(`std/hal/devices/esp32c3/simnet.gyr`); docs/sim_net.md §5, §6, §8.
