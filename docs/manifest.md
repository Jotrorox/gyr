# Device manifests — the specification of `src/manifest.c`

This file is the spec of registers and device manifests (Phase 1, task 10).
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

A device manifest is Mote source: the module `hal.devices.NAME` in the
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

The device is `hal.devices.NAME` when `mote check --target NAME` is given
(it is loaded even if no file imports it), else the one loaded module
that declares `DEVICE` with type `hal.device.Device`. Two device
manifests in one program are an error. Without a device, registers and
claims are still checked; vectors are not.

`mote check --manifest` prints the device table.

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

- **Address**: a data-space address, an expression of type `usize`
  evaluated by comptime. On AVR that is the I/O address plus 0x20, so one
  number serves `lds`/`sts`, `in`/`out` and `sbi`/`cbi`. (The datasheet's
  "0x18 (0x38)" is written `@0x38`.) A register must lie between the I/O
  base and the start of SRAM, and must not overlap another.
- **Type**: `bits(uN) { ... }` or a plain unsigned `uN`. Bit fields are
  listed **from bit 0 up**; `_` is reserved space. `pb0..pb5: 1` is six
  1-bit fields `pb0` … `pb5`. The names must differ only in a trailing
  number that counts up (a leading zero, `a00..a07`, keeps the width).
- **Access**: `rw` (the default), `ro`, `wo`, `w1c` or `w1t`. `access K`
  sets every field (or a register without fields); `access { f: K, ... }`
  sets single fields (ranges allowed); `access K { ... }` does both.

| kind | meaning |
|---|---|
| `rw` | read and write |
| `ro` | read-only; the hardware ignores writes |
| `wo` | write-only; reads as 0 (a strobe such as FOC0A, USITC) |
| `w1c` | a flag: writing 1 clears it, writing 0 does nothing |
| `w1t` | writing 1 toggles something (PINB toggles PORTB), 0 does nothing |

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
| `DEVICE` | `Device` | name, `arch` (`Arch.Avr25`, `Arch.Avr5`), `osc` (internal oscillator), `clock` (system clock with factory fuses), `signature`, `flash`/`sram`/`eeprom` (`Memory { start, size, page }`), `io` (`Io { base, bit_end, end }`), `reserved` |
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
  `SLEEP` does not list (`test/manifest/err_sleep.mt`);
- an `ENABLES` entry whose vector is not in `VECTORS` or is the reset,
  whose register is not one of the device's own, or whose field that
  register does not have; and a vector but the reset that no entry
  names (§12, `test/manifest/err_enables.mt`);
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
are pass_reach's error, and only when both are bound.

## 7. Pin claims

`#[claim(p)]` on a function says that calling it claims the pin passed as
its parameter `p`, which must have type `hal.device.Pin`. At every call
the argument must be a constant naming a pin (directly, as `PB0`, or
through another constant, `const LED = PB0`), or the calling function's
own `#[claim]` parameter, which passes the caller's claim on and is not a
new one. Each pin is claimed at most once in the whole program; a second
claim is an error in doc.pdf's wording, `PB0 already claimed by `led``,
naming the binding whose initialiser holds the first claim (`PB0 already
claimed` when the first claim initialises no `let` or `var`), with a note
at the first claim (`PB0 is first claimed here`). Claims are counted per
call site, reachable or not (reachability is task 12).

## 8. What later passes rely on

- `struct manifest` (manifest.h) is the only source of device facts after
  this pass; the queries are `manifest_reg`, `manifest_pin`,
  `manifest_vector`, `manifest_irq` and `manifest_senses`.
- A field write lowers to `field_rmw` (task 11) with the register's
  address, the field's mask and width. The backend uses `sbi`/`cbi` for a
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
`mote check --manifest` prints the table under `sleep`, one mode a line
with its wake sources, the names in a column as wide as the longest
(`ExtendedStandby` on the ATmega328P). The cases are `test/exec/err_wake.mt` and
`err_wake_adc.mt`.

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
them. `mote check --manifest` prints the table under `enables`, a vector
and its `REG.field` a line.

The backend reads it (docs/avr.md §4): a store of the program that may
set the enable of a vector the program does not bind is an error naming
the vector, and the vector table ends at the last bound vector only when
no unbound vector can be enabled. A manifest without `ENABLES` keeps the
full table and checks nothing.
