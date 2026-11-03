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

`io` is in data addresses: `sbi`/`cbi`/`sbis`/`sbic` reach
`[base, bit_end)`, `in`/`out` reach `[base, end)`, `lds`/`sts` reach
everything. A register is **sbi-reachable** when it is one byte inside the
first range; `struct mf_reg` records `bit` and `inout`.

`reserved` bytes at the top of SRAM belong to the runtime (task 18 keeps
the trap reason there). The sense facts are what task 18 checks
`pcint.enable(btn, edge = falling)` against: a pin change interrupt
senses `change` only.

## 5. Consistency checks

The manifest pass reports, at the declaration:

- I/O ranges that do not nest (`base <= bit_end <= end <= sram.start`), or
  `reserved` not smaller than SRAM;
- no `VECTORS`, or a vector listed twice;
- two pins with the same port and bit;
- an interrupt whose vector is not in `VECTORS`, that senses nothing,
  that is listed twice, or that lists a pin the device does not declare;
- a register outside the I/O memory, or overlapping another (reported at
  the one declared later, or at the program's when one of the two is the
  device's). This holds for every `reg` in the program, not only the
  manifest's: a driver or the program may declare registers too, and
  they join the device table (so the sbi-reachability query answers for
  them).

## 6. Interrupt vectors

With a device, the first argument of every `#[isr(...)]` must name one of
its vectors, not vector 0, and no vector has two handlers.

## 7. Pin claims

`#[claim(p)]` on a function says that calling it claims the pin passed as
its parameter `p`, which must have type `hal.device.Pin`. At every call
the argument must be a constant naming a pin (directly, as `PB0`, or
through another constant, `const LED = PB0`), or the calling function's
own `#[claim]` parameter, which passes the caller's claim on and is not a
new one. Each pin is claimed at most once in the whole program; a second
claim is an error that notes the first. Claims are counted per call site,
reachable or not (reachability is task 12).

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
