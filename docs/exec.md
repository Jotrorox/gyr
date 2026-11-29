# The executors — the specification of `std/exec/micro` and `std/exec/full`, and of what the compiler does for them

This file is the spec of Phase 1's executor (task 18): the micro executor
that runs `async fn main` on a part, written in Gyr in
`std/exec/micro/micro.gyr`; the HAL modules it needs (`hal.timer`'s
`after`, `hal.gpio`'s `edge`, `hal.pcint`, `hal.power`); the trap policy
at the next boot (`power.wake_cause()`, `#[trap] fn on_trap`); and the
compiler support all of this rests on, which other specs detail where
their code is (docs/async.md, docs/passes.md, docs/ir.md, docs/avr.md,
docs/manifest.md). The code follows this file; when they disagree, the
code is wrong or this file is changed first, in the same commit.

doc.pdf, "Concurrency": "The micro executor (Tier 0) is the full executor
with everything that needs a table removed: ≤ 8 tasks, no pools, waits
only on `timer.after`, `pin.edge` and an `Atomic<bool>` flag, round-robin
polling that checks each task's own deadline, u16 ticks from one 8-bit
timer overflow ISR, Atomic / Critical / Queue only, one priority level",
and "The executor polls only tasks whose ready bit is set and sleeps when
the mask is empty".

## 1. Entry: how `async fn main` runs

- **Loading.** When the root module declares `async fn main` and the
  program has a device (`--target NAME`, or a loaded `hal.devices`
  module), the front end loads the module `exec.micro` of the standard
  library as if a file imported it (`driver.c`, `front_end`); with a host,
  `exec.full` (§16). Without a device or a host nothing is loaded and
  `gyr build` reports that the executor is missing; `gyr ir` and `gyr
  check` work as before.
- **Entry point.** `pass_reach` (docs/passes.md §2) adds `exec.micro.run`
  as an entry point after `main` and marks it `IRF_START` (the dump says
  `start`). After async lowering `main`'s poll is no entry point: `run`
  calls it (§2). The backend builds `run` as it builds a `fn main() ->
  never`: the startup falls into it, it has no prologue (docs/avr.md §3).
- **Task 0.** `async fn main` is task 0, slot 0 (docs/async.md §6). Its
  slot is zero-filled like every task slot; on the executor its poll
  treats IDLE as START, so the first poll of slot 0 starts it and `run`
  needs no store to start main.

## 2. Built-ins, and the language support they need

**`#[intrinsic]`.** A function of the standard library declared
`#[intrinsic] fn NAME(...)` without a body is a built-in: each call lowers
to the IR instruction `intrinsic NAME(args)` (docs/ir.md §4), whose
arguments are scalar operands; an `async` one gives a `Future`. The
parser accepts the missing body only with the attribute, the type checker
refuses it outside the standard library (`#[intrinsic] is for the
standard library's built-ins; fn N is not in it`) and on a function with
a body, and lowering refuses a name the IR has no built-in for. The
built-ins:

| module | built-in | meaning | who expands it |
|---|---|---|---|
| `exec.micro` | `slots() -> u8` | the number of task slots of the program | async lowering: an immediate |
| `exec.micro` | `poll(slot: u8) -> bool` | polls task slot `slot` | async lowering: a call of that slot's poll function with the slot's state (a chain of tests when `slot` is not a constant); `false` for no slot |
| `exec.event` | `async fn pending()` | a future pending at its first poll and ready at the next | async lowering, a leaf (docs/async.md §9) |
| `hal.cpu` | `cli()`, `sei()` | the interrupt flag | backend |
| `hal.cpu` | `cpu_sleep(sei: bool)` | `sleep`, after `sei` when asked (`sei ; sleep` cannot be split by an interrupt) | backend |
| `hal.cpu` | `boot() -> u16` | the boot record (§6) | backend: `lds` of the reserved word |
| `hal.cpu` | `restart()` | resets the part as the board allows: the watchdog in reset mode, shortest timeout (the caller then loops); behind a micronucleus bootloader a jump into it (docs/hw.md §5) | backend: the timed sequence, or `rjmp __reboot` |
| `hal.cpu` | `bound(vector: u8) -> bool` | whether the program binds that vector (its number in `VECTORS`) | the constant folding, once `pass_reach` has bound the handlers and the operand is a constant |

`hal.cpu` is the standard library's own: doc.pdf gives a program no
construct for the interrupt flag, and a program sleeps through
`hal.power`.

**Defaults.** A parameter may have a default: `fn enable(i: &Input, edge:
Edge = change)`. The default's names are resolved in the function's
module (not seeing the parameters); it is checked against the
parameter's type once; a call that leaves the parameter out gets the
argument `edge = change` added by the type checker, so every later pass
sees an ordinary named argument. doc.pdf calls `pcint.enable(btn)` and
`pcint.enable(btn, edge = falling)`, `input(pullup)` and `input()`.

**Borrowed arguments.** A local, parameter or static of type `T` passed
for a parameter of type `&T` (shared) is borrowed, as the receiver of a
method call is: the type checker writes the `&` into the call, so the
later passes see `&btn`. doc.pdf's `pcint.enable(btn)` keeps the affine
`btn` for `btn.is_low()` afterwards. A `&mut T` parameter still wants
`&mut` written (the mutation stays visible).

**Ratios of quantities.** `a / b` with two quantities of one unit
(`Duration`, `Frequency`, `Voltage`, `Cycles`) is a plain number, how
many `b` fit in `a`, rounded down, in the unit's representation (`u64`,
`u32`, `u16`, `u32`): `d / TICK`, `DEVICE.clock / 1.hz()`. Units stay
opaque otherwise; `d * 2` and `d / 2` remain errors.

**`Atomic.swap(v)`** gives the old value and stores `v` in one step
(doc.pdf's `changed.swap(false)`): `intrinsic atomic_swap`.

## 3. The executor (`exec.micro.run`)

**State, in I/O bytes.** The executor keeps no RAM: three general purpose
I/O registers the manifest declares (`GPIOR0..2`, reached by `sbi`,
`cbi`, `sbis`, `sbic`), which the module `exec.event` owns: it holds what
the HAL's waits and the compiler's hooks need (`pending`, `ticked`,
`changed`, `wake`, `ready`), apart from `exec.micro` (the loop), which only
a program with `async fn main` loads:

| byte | holds |
|---|---|
| `GPIOR0` | the ready mask, as its complement: bit `j` clear means slot `j` is ready. The reset's 0 makes every slot ready, so main starts in the first round. |
| `GPIOR1` | events since the round started, set by interrupts: bit 0 a wake (§3.1), bit 1 a pin change (§5), bit 2 a tick (§4) |
| `GPIOR2` | the round's events: what `GPIOR1` held when the round began. Tasks test it (`event.ticked()`, `event.changed()`). |

**Set-up.** Interrupts stay off until the first round turns them on (the
startup sets no `I` for the executor, docs/avr.md §3). `run` is the first
code after the startup, so the registers
it sets hold their reset value, 0, and are written whole: when the
program binds `TIMER0_OVF` (a task can wait for time, §4), Timer0 at
clock / 64 (`TCCR0B = 3`) with its overflow interrupt (`TIMSK = 0x02`);
and `MCUCR` with `SE` and the sleep mode of §4.

**The loop.** Each round, with interrupts off:
`GPIOR1` moves to `GPIOR2` and is cleared; if it held anything, every
slot is ready (`GPIOR0 = 0`). If no slot is ready, the executor runs `sei ;
sleep`: an interrupt that came after
the test stays pending and wakes the part at once. Otherwise it turns
interrupts on and polls, in slot order, every ready slot, marking it not
ready first: `if slots() > j { if GPIOR0.bj == 0 { GPIOR0.bj = 1;
poll(j) } }`, written out for `j` = 0 … 7 so that `j` is a constant and
the bit test, the mark and the call fold (the test of a slot the program
does not have is a constant `false`). The round is round-robin: every
ready slot is polled once, in order, before the executor looks again.

### 3.1 What makes a slot ready

There are no wakers (they need a table). A slot is ready when something
it may wait for has happened, which the compiler arranges (docs/async.md
§6, §13):

- **spawn** calls `exec.event.ready(slot)` with the global index of the
  slot it started (a `cbi` for a constant). A task that main's first poll
  surely spawns, before any slot after main's is polled, needs neither
  the store of START nor `ready`: its poll treats IDLE as START, as main's
  does (docs/async.md §6, "auto-started");
- **interrupts** set an event bit: the standard library's handlers their
  own (tick, pin change); and **every store of `true`** (or of a value not
  known false) into an `Atomic<bool>` that some task waits on — a static
  named in a `wait()`, or any flag when one waits through a reference — is
  followed by `exec.event.wake()` (a `sbi`), in an ISR or anywhere: the
  concept's "ISR-to-task hand-off: the ISR … sets a Signal and wakes";
- **a task that finishes**, and `h.cancel()`, call `wake()`: whoever joins
  it, and the cancelled task itself, are polled.

An event makes every slot ready; each task re-tests its own condition
(its count, the pin, its flag) and suspends again when it is not met, so
a spurious poll costs one poll. A task that sets a flag another task
waits on wakes it through the same rule.

### 3.2 What polling relies on

docs/async.md §13: a poll never blocks; a pending poll saved everything;
a task can be polled any number of times. The poll function of a task
that only the executor polls (no future awaits it, nothing blocks on it)
gives nothing back.

### 3.3 `.block()` where no executor runs

doc.pdf, "Concurrency": "Code without an executor, and tests, call
rx.read().block(), which spins on the spot", and ".block() is allowed
only outside an executor". `.block()` polls the future in a loop until it
is ready (docs/async.md §10). The waits of §4 and §5 suspend on
`exec.event.pending()` and test the round's events in `GPIOR2`, which
only the executor's round latches from `GPIOR1`; and the tick runs only
when something starts Timer0. So `.block()` on a future that suspends on
`pending()`, itself or through what it awaits (`timer.after(d).block()`,
`btn.edge().block()`, an async fn that awaits them), does what the
executor's set-up and round would do for it (async lowering, `block_hooks`
and the `block` rewrite in `async.c`):

- **the tick**: when the program binds `hal.timer.tick`'s handler (it
  waits for time), the block first calls the manifest's `tick_start()`
  (Timer0 at clock / 64 with its overflow interrupt: `TCCR0B = 3`,
  `TIMSK.toie0 = 1`; the ATmega328P's writes `TIMSK0`; docs/manifest.md
  §11). It is called at each block, which restarts nothing: the counter
  keeps counting, and a manifest without `tick_start` is an error at the
  program's first such block;
- **the events**: before each poll, `exec.event.spin()` moves `GPIOR1`
  into `GPIOR2` and clears it, with interrupts off for the move (`cli ; in
  ; out ; sei ; out`, 10 bytes). The first turn throws away what happened
  before the wait, as the executor's first poll of a wait does: a change
  before `btn.edge().block()` does not end it, and the first tick of
  `timer.after(d)` comes within one tick (its count is `d / TICK + 1`).
  The `sei` is the startup's anyway: the program binds the handlers of
  the events it waits on, so the startup has set `I` (docs/avr.md §3).

`.block()` on a flag's wait spins on the flag (docs/async.md §9) and
needs neither. With the executor (`async fn main`), `.block()` on such a
wait is an error at the block (`.block() on G, a wait on the micro
executor's events, is allowed only outside an executor, and this program
runs async fn main on it; await it instead`): in an async fn the type
checker refuses `.block()` already, and a plain function the tasks call
would spin inside a poll, where the round that latches the events never
comes. `test/exec/block/`: `after.gyr` + `after.run.sim` (PB0 toggles
after every `timer.after(500.ms()).block()`, at the ticks its comment
derives), `edge.gyr` + `edge.run.sim` (`btn.edge().block()` after
`pcint.enable(btn)`: one toggle per press), `err_executor.gyr`.

## 4. Time: `hal.timer.after` and the sleep mode

- **The tick** (`hal.timer.tick`): Timer0 counts the clock divided by 64;
  each overflow, 256 counts, is a tick: `TICK = 16384 × 10⁹ / F_CPU` ns,
  16.384 ms at the ATtiny85's 1 MHz. The handler of `TIMER0_OVF` sets
  `GPIOR1.b2` and nothing else (`sbi ; reti`, 6 cycles). The module binds
  the vector only when a program uses it (docs/passes.md §2): `after`
  calls its `wanted()`, which does nothing else. The executor starts
  Timer0 when the vector is bound (`hal.cpu.bound`, §3): the clock runs
  from the start, and no `timer.after` site pays for starting it.
- **`timer.after(d)`** counts `n = d / TICK + 1`
  ticks down (the first tick may come at once): `loop { await
  event.pending(); if event.ticked() { left -%= 1; if left == 0 { return
  } } }`. The count is as wide as `n` needs: a byte when it fits one
  (4.1 s at 1 MHz), two bytes up to 65 535 ticks (17.9 min), four up to
  2³² − 1 ticks (2.2 years at 1 MHz, 51 days at 16 MHz), else eight,
  which `d / TICK + 1` fits for every `Duration` (a `u64` of ns), so no
  wait is cut short and there is no limit to report. `after` is written
  as four branches on `n`; for a constant `d` (the usual case, doc.pdf's
  `timer.after(1.h())`) the constant folding keeps only the branch it
  needs, so the short waits keep their size (`test/exec/accept.gyr`: one
  byte each) and `1.h()`, 219 727 ticks, counts in four bytes. A `d`
  computed at run time keeps all four loops (the code of each, and a
  state that holds the widest count, 8 bytes, the narrower ones sharing
  its bytes): the wide count is always there, so a run-time duration is
  never cut short either. It is only leaf waits, so stage flatten copies
  it into the task that awaits it (docs/passes.md §9.1) and the count is
  a field of that task's state: doc.pdf's "a 2-byte deadline per task"
  is this count, two bytes or less for any wait up to 17.9 min, and
  "checks each task's own deadline" is the task's poll testing it in
  every round that follows a tick. (Before, a count wider than two bytes
  was cut to 65 535 ticks without a word, against AGENTS.md's "hitting a
  limit is an error"; `test/exec/long/minutes.run.sim` runs an 18-minute
  wait to its 65 918th tick, `hour.gyr` shows the four-byte count.)

  *Deviation from the plan*, which says "timer.after on a 16-bit tick
  counter advanced by the Timer0 overflow ISR": there is no global
  counter; each wait counts its own ticks down. A global `u16` would cost
  two bytes of RAM and a 16-bit increment in the handler (the 8 bytes of
  the acceptance test leave no room for it), and each wait would still
  need its deadline.
- **The sleep mode.** Timer0 runs in idle only (the manifest's `Mode`:
  idle stops nothing, `AdcNoise` and `PowerDown` stop its clock). So the
  mode follows from what the tasks can wait for, which the compiler
  knows: when the program binds `TIMER0_OVF` (some task can wait for time:
  `timer.after` is reached), the executor sleeps in `Mode.Idle`; else in
  `Mode.PowerDown`, from which only a pin change, `INT0`'s low level or
  the watchdog wake the part, so a program that never waits for time
  costs nothing between its events. The mode is set once, at the start.
  (A program that binds `TIMER0_OVF` with a handler of its own gets the
  same: Timer0 running at clock / 64 with its interrupt, idle sleep; its
  `main` may configure the timer as it likes afterwards.)

## 5. Pins: `pin.edge`, `hal.pcint` and the manifest's senses

- **`btn.edge(e = change)`** (`hal.gpio`) waits like `after`: `loop {
  await event.pending(); if event.changed() { return } }`. The first poll
  is pending, so a change before the wait does not count. The handler of
  `PCINT0` (in `hal.gpio.edge`, bound only when a program uses `edge`,
  which calls its `wanted()`) sets `GPIOR1.b1`. The pin's pin change
  interrupt is the program's to turn on, `pcint.enable(btn)`, as in
  doc.pdf's Tier 0 example: arming it is part-specific (`hal.pcint`), and
  `hal.gpio` stays a module for any part. Forgetting it is an error, not
  a hang: when the program binds `hal.gpio.edge`'s handler for a vector V
  (it waits on an edge) and keeps no function that is not a wait and
  carries `#[sense(_, V)]` (`pcint.enable`, or the program's own), the
  reach pass reports each kept `edge` call (`this wait on a pin change
  never ends: …; call hal.pcint's pcint.enable(btn) first`, naming the
  call's pin; docs/passes.md §2). The check is per vector, not per pin:
  enabling one pin satisfies every wait. A change of any pin enabled
  wakes every edge waiter; Phase 1 does not check that one event has one
  waiter (doc.pdf: "the compiler checks that no event has two waiters at
  once").
- **`pcint.enable(i, edge = change)`** and `disable(i)`: the pin's changes
  raise `PCINT0` (the program's own handler, as in doc.pdf's Tier 0
  example).
- **`#[sense(param, VECTOR)]`** on both: at every call the edge given for
  `param` must be a constant (`falling`, `Edge.Falling`) that the pin
  interrupt on `VECTOR` can sense, by the manifest's `INTERRUPTS`
  (docs/manifest.md §9). On the ATtiny85 `PCINT0` senses `change` only:
  `pcint.enable(btn, edge = falling)` is an error that suggests
  `pcint.enable(btn)` and a level test, as doc.pdf says.

## 6. Power: sleep, reset, and why the part started

- **`power.sleep(mode, wake_on = [...])`**: the register sequence of the
  ATtiny85: `MCUCR`'s mode bits and `SE` in one write, `sleep`, `SE`
  cleared. `mode` is the manifest's `Mode`; `wake_on` lists the manifest's
  wake sources (a `Wake` constant per vector: `PCINT0`, `INT0`, `WDT`,
  `TIMER0_OVF`, `USI_START`, …) the program counts on. On this part
  nothing has to be set up for them beyond their own interrupts. The list
  is checked: `sleep` carries `#[wake(mode, wake_on)]`, and a constant
  source that cannot wake the part from a constant mode, by the
  manifest's `SLEEP` (the datasheet's table of sleep modes,
  docs/manifest.md §10), is an error naming the modes it does wake the
  part from: `power.sleep(Mode.PowerDown, wake_on = [TIMER0_OVF])` is
  refused, since Timer0 stops in power-down (doc.pdf: "one wrong
  edge/level fact becomes a button that never wakes the part").
- **`power.reset() -> never`**: `hal.cpu.restart()`, then a loop: the
  watchdog in reset mode with its shortest timeout (16 ms); behind a
  micronucleus 1.x bootloader, which a watchdog reset would leave
  resetting every 16 ms, a jump into the bootloader instead (docs/hw.md
  §5).
- **The boot record.** A trap writes a reason code and the faulting
  address to the reserved word and resets through the watchdog
  (docs/avr.md §7). When a program reads it (`power.wake_cause()`, which
  uses the built-in `boot`), the startup reads and clears `MCUSR`, stops
  the watchdog, and turns the reserved word into the boot record: after a
  watchdog reset whose word holds a trap the handler wrote (a reason in
  bits 12–14, bit 15 clear) it sets bit 15, so a later reset does not
  report that trap again; after any other reset the word becomes `MCUSR`'s
  flags in the low byte and 0 above.
- **`power.wake_cause() -> Option<Cause>`** (doc.pdf: "power.wake_cause()
  answers at the next boot", used as `== Some(...)`): `None` after
  power-on; else `Some(Cause.External)`, `Some(Cause.BrownOut)`,
  `Some(Cause.Watchdog)` or `Some(Cause.Trap(t))`. A `Trap` holds the
  word: `t.reason()` is a `Reason` (`Overflow` = 1, `DivZero`, `Shift`,
  `Bounds`, `Unreachable`, `Cancelled` = 6, the codes of docs/avr.md §7)
  and `t.addr()` the byte address of the failing check's trap call.
- **Behind micronucleus** (the Digispark) a trap and `power.reset()`
  jump into the bootloader instead, and the bootloader clears the
  reserved word: only the `#[trap]` hook sees the trap, and
  `wake_cause()` reads `MCUSR`'s flags alone (docs/hw.md §5).
- **`#[trap] fn on_trap(t: Trap)`**: doc.pdf's optional hook. The trap
  handler calls it after writing the reserved word and before starting
  the watchdog, with the word as its `Trap` (a two-byte struct, passed by
  value in `r25:r24`, docs/avr.md §5, §7). It is an entry point, there
  is at most one, it takes `hal.power.Trap` and gives nothing back, and it
  must not trap itself: it is `#[checkfree]` (docs/passes.md §6).

## 7. The HAL modules

| module | file | what | parts |
|---|---|---|---|
| `exec.micro` | `std/exec/micro/micro.gyr` | `run`, `slots`, `poll` | any whose manifest has `exec_tick`, `exec_sleep` (docs/manifest.md §14) |
| `exec.event` | `std/exec/event/event.gyr` | `pending`, `wake`, `ready`, `ticked`, `changed`, `spin` (§3.3) | any with `GPIOR0..2` |
| `hal.cpu` | `std/hal/cpu/cpu.gyr` | `cli`, `sei`, `cpu_sleep`, `boot`, `bound`, `restart` | any |
| `hal.timer` | `std/hal/timer/timer.gyr` | `delay(d)`, `after(d)` | any |
| `hal.timer.tick` | `std/hal/timer/tick/tick.gyr` | `TICK`, the `TIMER0_OVF` handler, `wanted()` | any with `TIMER0_OVF` |
| `hal.gpio` | `std/hal/gpio/gpio.gyr` | `input(pull = Pull.Floating)`, `edge(e = change)` (and task 15's) | any with port B |
| `hal.gpio.edge` | `std/hal/gpio/edge/edge.gyr` | the `PCINT0` handler of `edge`, `wanted()` | any with `PCINT0` |
| `hal.pcint` | `std/hal/pcint/pcint.gyr` | `enable(i, edge = change)`, `disable(i)` | any whose manifest has `pcint_on`, `pcint_off` |
| `hal.power` | `std/hal/power/power.gyr` | `sleep`, `reset`, `wake_cause`, `Cause`, `Trap`, `Reason` | ATtiny85 |

On the RP2040 every module of this table has its Arm file (§13, docs/manifest.md §19).

**Parts.** A module that drives one part's registers names the part: it
imports them from its manifest (`use hal.devices.attiny85.{GIMSK,
PCMSK}`). The others use only what every manifest gives through the
device prelude: the ports, `GPIOR0..2`, the names of §5 and §6
(`change`, `pullup`, `Mode`, `TIMER0_OVF`, …; the ATmega328P's manifest
gives them too). A synchronous program loads neither `exec.micro` nor
anything part-specific unless it says so, so `use hal.{gpio, timer}`
checks on either part. A part-specific module loaded into a program for
another part is one error, before any name is resolved (`driver.c`,
`part_mismatch`), at the program's `use` that brings it in (or at `async
fn main` for the executor), with a note where the module names its part:

```
error: module hal.pcint is written for the attiny85 (it uses hal.devices.attiny85), and the program's device is the atmega328p
```

The executor's Timer0 and sleep registers, and `hal.pcint`'s mask and
enable, have other names on each part (`TIMSK` and `MCUCR` on the
ATtiny85, `TIMSK0` and `SMCR` on the ATmega328P): each manifest writes
them in its hooks `exec_tick`, `exec_sleep`, `pcint_on` and `pcint_off`
(docs/manifest.md §14), which the two modules call through the device
prelude, so neither names a part and `async fn main` with `hal.pcint`
runs on both (`test/exec/m328p/async.gyr`, `pcint.gyr`; `test/avr5/`
builds and simulates it on a made-up avr5 part). `hal.power` still names
the ATtiny85 (`test/exec/m328p/err_power.gyr`).

## 8. Sizes

- **The acceptance program** (`test/exec/accept.gyr`: async main toggles
  PB0 every `timer.after(500.ms())` and spawns the button task, which
  turns on its pin change interrupt, waits for `btn.edge()`, waits
  `timer.after(20.ms())` and toggles the relay when the button reads
  pressed): **4 bytes of RAM** (each task's tag and its one-byte count),
  within the goal of 8; **200 bytes of flash**, within the goal of 220.
  Where they go: the vector table 12 (it ends at `TIMER0_OVF`, vector 5,
  the last one bound, docs/avr.md §4), the startup 12 (`eor r1, r1` and
  the clear loop of `.bss`; no `sei`, the executor's), the two handlers 8,
  the executor 50 (its set-up 12: Timer0, its interrupt and the sleep
  mode, written whole; the round 26 with a `cpse` for "anything
  happened"; 6 per slot), main's poll 42 and the button's 76, both inlined
  into the executor's loop (docs/passes.md §9). The button is
  auto-started (§3.1): main's spawn is no code. Per suspension the poll
  stores the count and the tag (6–10 bytes); a dispatch test whose
  compare its only predecessor made already reuses the flags
  (docs/avr.md §6.1). `test/exec/accept.gyr` locks the number (its
  golden).
- **doc.pdf's Tier 0 example** (`test/exec/tier0/tier0.gyr`, verbatim):
  92 bytes of flash, 1 byte of RAM, 3 bytes of stack, against doc.pdf's
  "~90 bytes of flash, 1 byte of RAM, stack depth 4 bytes". The vector
  table is 6 (reset, `INT0` and `PCINT0`, the last one bound,
  docs/avr.md §4), the startup 8 (`eor r1, r1`, `sts` of r1 for the one
  byte of `.bss`, `sei`, §3), main 66 and the handler 12. Main: the pins'
  set-up 12 (`sbi DDRB, 0`, `sbi PORTB, 2`, `sbi PCMSK, 2` and GIMSK's
  `in ; ori ; out`; `output()`'s `cbi PORTB, 0` and `input()`'s `cbi
  DDRB, 2` store the reset value and emit nothing, §6.2), sleep's
  sequence 16 (`MCUCR & 0xC7 | mode << 3 | 0x20` is `in ; andi ; ori ;
  out`, the two constant ORs one `ori`, §6.1, then `sleep` and `SE`
  cleared), the swap of `changed` 14 with its interrupt guard and its
  test 4, the 20 ms delay 12, the pin test 4, the toggle and the jump
  back 4. The rest of the way to ~90 would take what Phase 1 does not
  do: GIMSK's reset value (only the ports' are known, §6.2), or a
  one-byte swap without the guard.

## 9. Tests

`test/exec/`: `accept.gyr` (the size golden) and `accept.run.sim` (the
button pressed at 100 ms, bouncing at 104/112 ms, released at 300 ms and
pressed at 500 ms; the relay toggles exactly twice, at the cycles its
comments derive), `tier0/` (doc.pdf's example verbatim, `--strict-timing`,
and its run: one toggle for one press), `budgets.gyr` (doc.pdf's two
handlers within their budgets, `--strict-timing`), `err_sense.gyr`
(`edge = falling` and `edge(rising)` refused with the suggestion),
`err_edge_unarmed.gyr` (`accept.gyr` without `pcint.enable(btn)`, and a
`gpio.edge(pin)` wait: refused, each with its pin),
`names.gyr`, `err_names.gyr` (the manifest's names through the device
prelude), `trap/wake.gyr` + `wake.run.sim` (an overflow traps, the
watchdog resets the part, the reserved word holds the overflow code, and
`wake_cause()` reports it), `trap/hook.gyr` + `hook.run.sim` (the
`#[trap]` hook runs before the reset), `trap/err_hook.gyr`.
`m328p/` (a synchronous `hal.gpio` and `hal.timer` program checks on the
ATmega328P; `hal.pcint` and `async fn main` there are one error each).
`block/` (`.block()` without the executor, §3.3), `long/` (waits past the
two-byte count, §4), `err_wake.gyr` and `err_wake_adc.gyr` (`wake_on`
checked, §6), `timeout.gyr` + `timeout.run.sim` (the select that stands
for `with_timeout`, §11), `conc.gyr` (doc.pdf's `main` with its spawn as a
statement, docs/async.md §6).
`test/sim_corpus.sh` builds and runs every `async fn main` program of the
suite on the executor. `test/types/` has the language support of §2
(`ok_default_param`, `ok_autoborrow`, `ok_unit_ratio`,
`ok_intrinsic_std` and their `err_` halves), `test/opt/libisr/` the
binding rule of library handlers, `test/ir/exec.gyr` the built-ins.

## 10. Errors

| error | at |
|---|---|
| `#[intrinsic] fn N has a body; a built-in has none` | the function |
| `#[intrinsic] is for the standard library's built-ins; fn N is not in it` | the function |
| `'N' is declared #[intrinsic], but the IR has no built-in of that name` | the call |
| `V on the D cannot detect E; it senses S, so use F(A) and test the pin's level where the change is handled` | the edge argument |
| `the edge given to 'F' must be a constant (…), so the compiler can check it against V` | the argument |
| `vector V has two handlers: A, and B, which the program binds by using module M` | the program's handler |
| `this wait on a pin change never ends: nothing in the program turns V on; call hal.pcint's pcint.enable(P) first` | each kept `edge` call |
| `a #[trap] function is fn N(t: Trap), with hal.power's Trap, and gives nothing back` | the function |
| `module M is written for the P (it uses hal.devices.P), and the program's device is the Q` | the program's `use` (or `async fn main`) |
| `the program has two #[trap] functions, A and B` | the second |
| `S does not wake the D from Mode.M, which only … wake; sleep in Mode.N` | the wake source (docs/manifest.md §10) |
| `async fn main runs on the micro executor, std's exec.micro, which was not loaded …` | `gyr build` |
| `.block() on G, a wait on the micro executor's events, is allowed only outside an executor, …` | the block (§3.3) |
| `.block() on a wait for time needs the tick started, and the manifest of D has no fn tick_start()` | the program's first such `.block()` (§3.3; test/exec/notick) |

## 11. Not in Phase 1: `with_timeout` and `join`

Phase 2 has both on the full executor (§14.8); on the micro executor
what follows still holds.

doc.pdf, "Concurrency": "join(a, b) and with_timeout(d, fut) are plain
functions. All of them lower to nested states, never to extra tasks; on
the micro executor select is limited to two arms and with_timeout to a
single wait", and its Tier 2 server writes `while let Ok(req) = await
with_timeout(10.s(), http.read_request(…))`. Neither is in Phase 1: the
standard library has no `with_timeout` or `join`, so a call is `'with_timeout'
is not defined`. Both take futures as arguments, which the Phase 1 async
lowering does not support (docs/async.md §14: a future as a parameter),
so they cannot be written in Gyr yet, and the compiler has no built-in
for them. On the micro executor `with_timeout(d, wait)` is a `select` of
the wait and `timer.after(d)`, and that is what a program writes:

```
let pressed = select {
    _ = btn.edge() => true,
    _ = timer.after(2.s()) => false,
}
```

(`test/exec/timeout.gyr` and `timeout.run.sim`: a press within 2 s, and
2 s without one, each take their arm at the tick the comment derives.)
`join(a, b)` is `await a` then `await b` for two spawned tasks' handles
(both run meanwhile), or two awaits in a row for plain futures.

## 12. Shared data: `Atomic`, `Critical`, and no `Queue`

doc.pdf, "Interrupts and signals": "Shared data must be Atomic<T>, a
Critical<T> cell, or a lock-free Queue<T, N>", and the micro executor has
"Atomic / Critical / Queue only". docs/calls.md §2 is the rule that an
ISR touches nothing else; this section is what the two cells are.

Both are built-in types (names every module sees, like `Option`), made
by `Atomic.new(v)` / `Critical.new(v)` in a static's initialiser (`static`
or `static var`; anywhere else the IR refuses it), laid out as their
value. In Phase 1 the value `T` is what the AVR moves with interrupts
masked, a register's worth: an integer, a `bool`, a unit quantity or a
`bits` value. Anything else is an error at the type, `Critical<T> holds
an integer, a bool, a unit quantity or a bits value in Phase 1, not P`
(`test/types/err_atomic_elem`); doc.pdf names no `T` for either.

- **`Atomic<T>`**: `load()`, `store(v)`, `add(v)`, `sub(v)`, `swap(v)`
  (§2), `or(v)` and `and(v)` (Phase 2, §14.2: a ready bit set from an ISR), and `wait()` on `Atomic<bool>` (docs/async.md §9);
  `intrinsic atomic_*` (docs/ir.md §7).
- **`Critical<T>`**: doc.pdf shows the type and no method, so Phase 1
  gives it the two a cell needs: `get()` gives the value and `set(v)`
  stores it, each with interrupts masked. They lower exactly as an
  Atomic's `load` and `store` (`intrinsic atomic_load` / `atomic_store`
  on the static's address): one instruction for one byte; otherwise
  `in r27, SREG ; cli`, the bytes, `out SREG, r27`; no masking inside an
  ISR, where interrupts are off already (docs/avr.md §6.5). A
  read-modify-write (`c.set(c.get() + 1)`) is two critical sections, not
  one; a `with { … }` form running a block on `&mut T` with interrupts
  masked is not in Phase 1 (doc.pdf shows none, and its `T` would be
  the aggregates Phase 1 does not hold). `test/types/ok_critical`,
  `test/ir/unwrap.gyr`, `test/calls/ok_isr_safe.gyr`.
- A method an Atomic or a Critical does not have is an error that lists
  the ones it has (`Critical<u16> has no method 'frobnicate' (it has get
  and set)`, `test/types/err_critical_method`); so is an associated
  function other than `new`. A Pool's are the same (docs/bytes.md §5).
- **`Queue<T, N>`** is not in Phase 1: doc.pdf's Phase 1 summary lists
  "the ISR/Atomic/Critical model" and no queue, and the standard library
  has no `Queue`, so a use is `'Queue' is not defined`.

## 13. On a Cortex-M part: the RP2040

Phase 2 task 25 gives the RP2040 the same modules with the same names and
interfaces, each a module's Arm file (docs/manifest.md §19), so a Phase 1
program with the RP2040's pins runs unchanged (test/rp2040/: the
acceptance program, the heartbeat, the blocks, Tier 0, a timeout, a
70-second wait's four-byte count, a trap hook, a UART echo). What differs:

- **The events** (`exec/event/event.arm.gyr`): an Arm part has no general
  purpose I/O registers, so the executor's state is statics: the ready
  mask's complement (`ready_not`, a byte .bss starts at 0: every slot
  ready), one `Atomic<bool>` per event (`woken`, `ticks`, `changes`),
  which an interrupt sets with one `strb` (`wake()`, `tick()`,
  `change()`, all `#[isr_safe]`), and the round's events (`round`).
  `latch()` moves the three into `round` and clears them with interrupts
  off; `ticked()`, `changed()`, `ready(slot)`, `pending()` and `spin()`
  are event.gyr's. 7 bytes of RAM.
- **The loop** (`exec/micro/micro.arm.gyr`) is micro.gyr's, round for round;
  when no slot is ready it sleeps with `cpu.cpu_sleep(true)`, which on
  Thumb is `wfi` with interrupts still masked, then `cpsie i`
  (docs/thumb.md §6.5): ARMv6-M's WFI wakes on a pending interrupt even
  while PRIMASK masks it, so one that came after the test is taken at the
  `cpsie` and nothing is lost (the AVR's `sei ; sleep`).
- **Time**: the tick is TIMER's alarm 0 every `EXEC_TICK_US` = 1000 µs of
  its 1 µs count, which the manifest's `exec_tick()` starts when the
  program binds `hal.timer.tick`'s handler (`cpu.bound(TIMER_IRQ_0.vector)`,
  as micro.gyr asks for `TIMER0_OVF`), and whose handler
  (`timer/tick/tick.arm.gyr`) acknowledges it, arms it one period after its
  last match (`exec_tick_ack()`: the ticks do not drift) and records the
  tick. `TICK` is 1 ms, so `timer.after(d)` counts `d / 1 ms + 1` ticks:
  between `d` and `d + 1 ms` (on the ATtiny85 at 1 MHz, between `d` and
  `d + 16.4 ms`). `timer.after`'s widths follow: a byte up to 255 ms, two
  up to 65.5 s, four beyond (test/rp2040/long.gyr waits 70 s). `.block()`
  starts the tick with the manifest's `tick_start()`. `timer.delay` is
  the backend's counted loop (docs/thumb.md §6.8). The core sleeps in WFI
  between ticks: every clock runs.
- **Pins** (`gpio/gpio.arm.gyr`): a pin of bank 0 (`GPIO0`…`GPIO29`).
  Configuring one takes IO_BANK0 and PADS_BANK0 out of reset (`banks_on`:
  two stores to RESETS_RESET's clear alias and one wait), selects the
  SIO's function in its `GPIOn_CTRL` (`function(bit, 5)`), and for an input
  writes its pad: input enabled, the pulls asked for (`pullup`,
  `pulldown`, none for `input()`; the reset's pad pulls down). The SIO's
  set, clear and xor registers make `set_high`, `set_low` and `toggle` one
  store each, touching no other pin; `is_high` reads `GPIO_IN`. For a pin
  known at compile time the 30-way choice of `GPIOn_CTRL` and of the pad
  folds to one store (the inliner copies a call whose constant arguments
  fold its callee small, docs/passes.md §9). `Input` carries its `bit` for
  hal.pcint.
- **Edges**: every pin of bank 0 interrupts on `IO_IRQ_BANK0` and can be
  asked for a level or either edge (the manifest's `INTERRUPTS`).
  `pcint.enable(i, edge)` (`pcint/pcint.arm.gyr`) clears an edge latched
  before and sets the pin's bits in `PROC0_INTEn` for the sense (`low`:
  the low level; `falling`, `rising`: one edge; `change`: both) and the
  interrupt at the NVIC; `disable` clears the pin's four bits. `edge`'s
  handler (`gpio/edge/edge.arm.gyr`) writes back each `PROC0_INTSn` to
  `INTRn` (the edges' bits are write-1-to-clear) and records a change; a
  low level keeps interrupting while the pin is low, as INT0's does on
  AVR. `#[sense]` names `IO_IRQ_BANK0`, so `pcint.enable(btn, edge =
  falling)` is allowed here. The reach pass's "this wait on a pin change
  never ends" holds unchanged.
- **Power** (`power/power.arm.gyr`): `sleep(mode, wake_on)` is `wfi` (the
  manifest's one `Mode`, `Idle`); `reset()` is SYSRESETREQ through AIRCR
  and waits; `wake_cause()` is `Some(Cause.Trap(t))` after a trap and
  `None` otherwise (the startup reads no reset cause, docs/thumb.md §7);
  `Trap.addr()` is the faulting call's byte offset from the image's
  start, modulo 8 KB.
- **The UART** (`uart/uart.arm.gyr`): UART0's PL011, `uart.tx(GPIO0, baud
  = 115200)` a `hal.traits.UartTx` (`Tx<baud>`, so the log table names its
  pin and baud, docs/fmt.md §4) and `uart.rx(GPIO1, baud = …)` a
  `UartRx` (`Rx`). Each takes UART0 out of reset, sets the divisors from
  the configured clock at comptime (`IBRD`, `FBRD`: `8 × clock / baud +
  1`, integer part `>> 7`, fraction `& 0x7F >> 1`, as the pico-sdk rounds),
  8N1 with the FIFOs, and the pin's function 2. `write` waits while the TX
  FIFO is full; `read` returns a byte from the RX FIFO, or turns on the
  receive and receive-timeout interrupts and waits; their handler
  (`uart/irq/irq.arm.gyr`, `UART0_IRQ`, bound only by a program that
  reads) turns them off and wakes the tasks. `Rx` is no generic type so
  that `read`, which binds the handler, is no instance (docs/passes.md
  §2: library handlers are bound by what pass_reach keeps, before
  instances are made). TX on GPIO0, 12, 16 or 28, RX on GPIO1, 13, 17 or
  29.
- **Resets**: a block leaves reset in the HAL module that uses it, and
  only there (IO_BANK0 and PADS_BANK0 in hal.gpio, which the PIO engine's
  `load` calls for its pins, docs/program.md §14.1; TIMER in the
  manifest's `exec_tick`, UART0 in hal.uart, PIO0/PIO1 in
  hal.engines.pio); the startup's `clock_init` brings up
  the crystal, PLL_SYS, clk_sys, clk_peri and the watchdog's 1 µs tick
  and nothing else.

**The same behaviour, up to the parts' clocks.** test/rp2040/*.run.sim run
each program as its AVR case's script does and state, per case, how the
two timelines differ: the RP2040 starts main some 1.1 ms after power-on
(its startup waits for the crystal and the PLL); its tick is 1 ms where
the ATtiny85's is 16.384 ms (0.993 ms on the Digispark), so a wait ends
up to one tick of each part apart; its edges reach the code within 10
µs. The log lines are the same records (test/rp2040/heartbeat.run.sim:
six heartbeats 501 ms apart and the press 20.2 ms after its first edge,
where the Digispark's are 500.457 ms and 20.85 ms).

**Sizes** (`gyr size --target rp2040`): test/rp2040/blink.gyr 524 bytes,
echo.gyr (a UART echo with a 16-byte ring buffer) 1092, each with the
256-byte second stage in front (docs/thumb.md §2; 268 and 836 without
it), of which echo's vector table up to UART0_IRQ is 148 and
`clock_init` 164; the executor's loop with the polls copied in, 380 in
echo.

**Tests**: `std/hal/{gpio,timer,uart,pcint,power}/tests/` (each with a
gyr.toml naming the RP2040, so `gyr test std` runs them on the
Cortex-M simulator), test/rp2040/ (above), `test/cm_corpus.sh`
(docs/thumb.md §13).

### 13.1 The Phase 2 gate's rehearsal: test/rp2040/gate

One project with the four first pieces of Phase 2 together: a growing
array on the data stack of `[memory] data` (docs/stacks.md; bounded in
main by `max = 16`, so its stack is proven: 72 bytes), the concept's
WS2812 body as a `program` the PIO engine lowers and places (docs/
program.md), `async fn main` on this executor, whose pushes wait on the
full FIFO asleep in WFI until PIO0_IRQ_0 (docs/program.md §14.2), and a
deferred log on UART0 at 115200 baud (docs/fmt.md). `test/rp2040/gate.sh`
builds it as the part image `gate.uf2` (the W25Q080 second stage in
front, docs/thumb.md §2), runs that file in the simulator from the boot
ROM's start through the second stage (docs/sim_rp2.md §2.1; main starts
at 11.3 ms, the boot ROM's model and the second stage running on the
ring oscillator) for 70 ms — twenty frames logged, PIO0_IRQ_0 taken 28
times by frames of 10 to 16 pixels — flashes the project directory by
copy with `--dry-run` to a fake BOOTSEL drive (docs/flash.md §9), and
locks `gyr stack`, `gyr timing`, `gyr size --stacks` and `--tasks` in
`test/rp2040/gate/expected/`; the case `gate/src/main.gyr` locks `gyr
size`: 2396 bytes of flash (2140 without the second stage), 116 of RAM
(2516 and 2260 before stage `inline` swept what its folding left
uncalled, docs/passes.md §9).

### 13.2 The boot ROM's USB boot: `hal.power.bootsel()`

`power.bootsel()` (`power/power.arm.gyr`) reboots the part into its boot
ROM's USB boot, as holding BOOTSEL at power-up does: the part comes up as
its drive (and PICOBOOT), ready for the next image. It is the manifest's
hook `rom_bootsel()` (docs/manifest.md §20.3), which finds the ROM's
function through its table with hal.cpu's `rom_u16` and calls it with
`rom_call` (docs/thumb.md §6.14): `reset_usb_boot` on the RP2040,
`reboot` with BOOTSEL after 10 ms on the RP2350. It returns only when the
part's boot ROM has no such function; a part whose manifest has no
`rom_bootsel` refuses the call (no such item). It is how a self-test
reports with nothing but USB (docs/hw.md §15); the simulator's stand-in
of the boot ROM ends the run there (docs/sim_rp2.md §2.3).

`power.bootsel_after(ms) -> bool` arms the same reboot `ms` milliseconds
ahead and returns at once: the watchdog counts the delay, so the reboot
comes whatever the program does meanwhile (hangs, faults, masks every
interrupt), and a reset of the part meanwhile (a trap's) boots into
BOOTSEL at once, the boot ROM finding the vector the call left in the
watchdog's scratch registers (datasheet §5.2.4). A second call arms it
again from its own time; `bootsel()` ends it with its own reboot, and
`power.bootsel_cancel()` disarms it (the watchdog stopped, the vector
cleared), so that a later reset boots the program again. It is the
manifest's hooks `rom_bootsel_after(ms)` and `rom_bootsel_cancel()`
(docs/manifest.md §20.3): on the RP2350 `reboot` without
NO_RETURN_ON_SUCCESS, which is asynchronous, `ms` at most 16 777 (the
watchdog's 24 bits of 1 µs ticks; more is clamped); the RP2040's
`reset_usb_boot` takes no delay, so there `bootsel_after` arms nothing and
gives false (as on the parts whose `rom_bootsel` does nothing). The
self-tests arm it so that a test that does not pass still comes back
(docs/hw.md §15.2).

## 14. The full executor (Phase 2, task 34)

doc.pdf, "Concurrency": "The full executor (Tier 1+) has a ready mask
sized to the task count, one hardware timer per executor from the
manifest, a static sorted deadline array, … and the sync primitives
Signal<T>, Channel<T, N>, Mutex<T> (cooperative, await-able, within one
program), PubSub<T, N>, Watch<T>, plus select, join and with_timeout,
which lower to nested states, not extra tasks", and "A peripheral future
… registers one waker per hardware event …; the compiler checks that no
event has two waiters at once. The executor polls only tasks whose ready
bit is set and sleeps (wfi …) when the mask is empty". The async lowering
of §1–§13 and docs/async.md does not change: a task is still its state
machine in a static slot, polled by the executor; what changes is the
executor underneath and how a task is woken.

| module | file | what |
|---|---|---|
| `exec.full` | `std/exec/full/full.gyr` | `run`, `slots`, `poll`, `Timeout`, `with_timeout`, `join`, `timeout_wait` |
| `exec.full` | `start.gyr`, `start.arm.gyr` | `clock_start`: the clock's set-up, per family |
| `exec.full` | `sync.gyr` | `Signal`, `Channel`, `Mutex` (`Lock`, `Guard`), `Watch` (`Seen`), `PubSub` (`Subscriber`) |
| `exec.event` | `std/exec/event/waker.gyr` | `exec_full`, `wake_bits`, `take_ready`, the timer queue, `register`, `fire`, `fired`, `wake_set`, `me` |
| `exec.event` | `clock.gyr`, `clock.arm.gyr` | `now`, `alarm`, `ticks_of`, the AVR's `clock_tick` |
| `exec.full` | `prio.gyr` | the priority executors' handlers (§15) |

### 14.1 Selection: `[std] exec`

`[std] exec = "full"` or `"micro"` in gyr.toml (read early by the
driver, `ct_toml_exec`, and in full with the rest, docs/manifest.md §13),
or `--exec full|micro` on the command line, which wins, picks the
executor of `async fn main`. Without either, a part's manifest may state
`EXEC: Exec = Exec.Micro` or `Exec.Full` (`hal.device.Exec`); without
that, the full executor runs where `CAPS.datastacks` is true (the plan's
rule: Tier 1 and up). The driver reads both from the manifest's tree
before anything is resolved (`device_default_full`), loads `exec.full` in
place of `exec.micro` and sets `program.exec_full`; `pass_reach` starts
`exec.full.run` as it starts `exec.micro.run` (§1).

A core block's executor is the image's unless `[core.N] exec` or `--exec
N=full|micro` names another (docs/cores.md §2): then both modules are
loaded, and `program.core_full[N]` says which one core N's program runs.

So the RP2040 runs the full executor by default, and the ATmega328P,
whose manifest says `EXEC = Exec.Micro`, keeps the micro one: a Phase 1
AVR program does not grow without asking (on the ATmega328P a 500 ms
blink is 190 bytes on the micro executor and 1514 on the full one). The
projects whose numbers earlier tasks locked keep the micro executor and
say so: `test/rp2040/gyr.toml` (§13's ports of the Phase 1 programs) and
`test/rp2040/gate/gyr.toml` (§13.1) with `[std] exec = "micro"`,
`test/program/pio/ws2812_async.gyr` and `ws2812_spin.gyr` with `--exec
micro` on their command lines. On the full executor they measure: the
RP2040's async 500 ms blink 1108 bytes (924 on the micro one),
ws2812_async 1760 (1744), the gate's rehearsal 2772 (2396; 2516 and 2140
without the second stage), and on the RP2350 the blink 860 (676) and the
gate 2552 (2200). §14.4 says what the full executor's bytes are.

**The HAL on either executor.** The HAL's waits and handlers are one set
of files for both executors. Where they differ they write `if
event.exec_full() { … } else { … }`: `exec.event.exec_full()` is an
`#[intrinsic]` that the lowering folds to `program.exec_full`, and an
`if` on it lowers only the branch the program's executor takes
(`exec_full_cond`, src/ir_lower.c), so a program on the micro executor
gets the IR it got before the full executor existed. Both branches are
type-checked, so every name in them must exist on every part.

### 14.2 Built-ins, and the statics the compiler sizes

| built-in | meaning | expanded by |
|---|---|---|
| `exec.full.slots()` | the number of wakers | async lowering: an immediate |
| `exec.full.poll(w)` | polls waker `w`: its static slot, or every live instance of its dynamic pool (§14.9) | async lowering |
| `exec.event.wake_bits(m)` | ORs `m`, cut to the wakers there are, into the ready mask (in an ISR or anywhere) | async lowering: `atomic_or` on `@exec.ready` |
| `exec.event.take_ready() -> u32` | the ready mask, and 0 left in it; called with interrupts masked | async lowering: a load and a store of 0 |
| `exec.event.tq_when(i)`, `tq_set_when(i, at)`, `tq_who(i)`, `tq_set_who(i, w)` | entry `i` of the timer queue | async lowering: `elem` of `@exec.tq_when`, `@exec.tq_who` |
| `exec.event.exec_full()` | whether the program runs the full executor | the lowering: a constant (§14.1) |
| `hal.cpu.mask() -> u8`, `unmask(s)` | a masked section: the interrupt state, then interrupts off; the state back | backend: `in SREG ; cli` / `out SREG`; `mrs PRIMASK ; cpsid i` / `msr PRIMASK` |

Async lowering makes, for a program on the full executor, `@exec.ready:
Atomic<u8>` (or `u16`, `u32`: as wide as the wakers need, at most
`EXEC_MAX_WAKERS` = 32), and the timer queue `@exec.tq_when: [u32; W]`
and `@exec.tq_who: [u8; W]`, one entry per waker (a waker has at most
one deadline queued). A full-executor built-in reached in a program that
does not run it is an error (`… belongs to the full executor, which this
program does not run`). `Atomic<T>` gains `or(v)` and `and(v)` (§12;
`intrinsic atomic_or`, `atomic_and`).

### 14.3 Wakers, the ready mask, the loop

A **waker** is a ready bit: every static task slot has one (its global
slot index, §6 of docs/async.md), every `#[pool(dynamic)]` one for all its
instances, after the static slots. `exec.event`'s `CURRENT` holds the
waker of the task being polled; a wait registers it. An event's **waker
slot** is an `Atomic<u8>` holding a waker plus one (0: nobody):
`register(&slot)` stores `CURRENT + 1` (on the micro executor it does
nothing), `fire(&slot)`, `#[isr_safe]`, swaps it with 0 and sets that
one ready bit (`1 << ((w - 1) & 31)`: there are at most 32 wakers, and the
mask proves the shift, so `fire` keeps no shift trap, docs/hw.md §13.1), and `fired(&slot)` (the slot is 0) tells the woken task
that its event came: a spurious poll registers again and goes on
waiting. A primitive with several waiters keeps a set, an `Atomic<u32>`
of ready bits (`me()` is the task's), woken with `wake_set(m)`.

The compiler's hooks keep their meaning: `exec.event.ready(k)` after a
spawn sets waker `k`'s bit; `wake()` — a task that finished, a
cancellation, a store into a flag some task waits on — sets every bit on
the full executor (a flag's `wait()` has no slot to register in; the
targeted hand-off is a `Signal`).

**The loop** (`exec.full.run`): the clock's set-up (`clock_start`,
§14.4), every bit set (the first round polls every slot, so main starts,
and the auto-started tasks of docs/async.md §6 start as on the micro
executor); then, round after round: when the alarm has fired, `expire()`
the timer queue; with interrupts masked take the ready mask; if it is
empty and no alarm is pending, `cpu_sleep(true)` — WFI with interrupts
still masked then `cpsie i` on a Cortex-M part (docs/thumb.md §6.5), `sei
; sleep` on AVR — so a waker set or an alarm raised after the test leaves
its interrupt pending, which ends the sleep at once: no wake-up is lost
between the test and the sleep; else interrupts on and, for every set
bit in waker order (written out for 32 wakers, folded by `slots()`),
`CURRENT` set and the waker polled. A bit set while a round runs is
polled in the next round.

**For tasks 35, 36, 37.** What an ISR (or another executor) uses to wake
a task is `exec.event.wake_bits(1 << w)` or, through an event,
`register`/`fire` on a waker slot; `wake_bits` is an `atomic_or` on this
executor's `@exec.ready`. A second executor is a second ready mask: §15
(task 35) makes one per executor instance from the tasks it places
there, routes `wake_bits` by the waker, and gives the built-ins that take
a mask the instance as an operand; §15.10 says what task 36 reuses. A
DMA channel's completion (task 37) registers in a waker slot the DMA
module owns (`static DONE: [Atomic<u8>; CHANNELS]`), its interrupt
`fire`s it — the "standard waker slot" — and the two-waiters check
covers it with no change (§14.6).

### 14.4 Time: the clock and the timer queue

The **clock** is `exec.event`'s `now() -> u32` in ticks:

- on a Cortex-M part the manifest's 1 µs count, `exec_now()` (TIMER's
  `TIMERAWL` on the RP2040); `alarm(at)` arms the manifest's alarm with
  `exec_alarm(at)` (alarm 0), which matches the count's low word, so an
  `at` that came already sets the alarm flag at once; the alarm's handler
  (`hal.timer.tick`, `TIMER_IRQ_0`) acknowledges it (`exec_alarm_ack`) and
  sets the flag; `exec_clock()` takes TIMER out of reset and turns the
  interrupt on, when the handler is bound. Between deadlines nothing
  interrupts the core;
- on an AVR part Timer0's overflow, the micro executor's tick (`TICK`,
  1.024 ms at 16 MHz), counted in `NOW` by `TIMER0_OVF`'s handler, which
  raises the alarm when `NOW` reaches the armed deadline.

**`[std] tick`** is what the part's timer can make. gyr.toml's value
reaches the manifest as `STD_TICK_US` (0 when not given), configured as
`DEVICE.clock` is (`configured_tick`, src/comptime.c), and the part's
constants follow; src/async.c refuses what cannot be, at gyr.toml:

- on an AVR part, on either executor, the tick is Timer0's overflow, 256
  counts of the clock divided by its prescaler, `TICK_PRESCALER` (the
  manifest's: 64 by default, else `STD_TICK_US × F_CPU / 256 000 000`),
  which `exec_tick` and `tick_start` write (`TICK_CS`) and both TICKs
  (hal.timer.tick's, this clock's) are made from: at 16 MHz `"128us"`,
  `"1024us"` (the default), `"4096us"` or `"16384us"`, the error naming the
  four at the part's clock (`test/exec/tick/avr_err/`; `test/exec/tick/
  avr/`: `"16384us"`, a wait of 100 ms is 7 ticks, 114.688 ms, with a
  sixteenth of the default's interrupts);
- on a Cortex-M part the micro executor's tick is an alarm of the 1 µs
  count every `EXEC_TICK_US` (1000 by default, else `STD_TICK_US`): any
  whole number of microseconds from 10 (an alarm under 10 µs apart would
  leave the core no time, `test/exec/tick/rp2_micro_err/`) to 1 s
  (`test/exec/tick/rp2_micro/`: `"100us"`, a wait of 250 us is 3 ticks);
- the full executor's clock there is the 1 µs count itself, whose alarm
  interrupts only at a deadline: a coarser tick would save no interrupt
  and lose resolution, and the u32 range is no reason either (a longer
  wait goes in steps, below), so `"1us"` is its one tick, and the error
  says why (`test/exec/full/tick/`). (TIMER's own tick generator divides
  clk_ref by at most 511, 42.6 µs, and is shared with the cpu engine's isr
  mode and hal.timer, so it is not the place for a coarser tick either.)

A part's manifest gives `exec_clock`, `exec_now`, `exec_alarm` and
`exec_alarm_ack` (the RP2040's and the RP2350's, with TIMER0's names, docs/manifest.md §14, §20); an AVR manifest
`exec_tick` and `exec_sleep` as for the micro executor (the set-up is
exec.full's `start.gyr`, loaded only with the full executor, so a part
without the hooks still checks).

**`timer.after(d)`** waits `n = ticks_of(d)` ticks (`d / tick + 1`):
the deadline `at = now() + n`, then `loop { if due(at) return;
schedule(at); await pending() }`, a leaf wait copied into the task (its
state keeps `at`, 4 bytes). `due(at)` is wrap-safe, `(now() - at) as i32
>= 0`, so a deadline lies less than 2³¹ ticks ahead; a longer wait goes
in steps of 2³⁰ ticks (17.9 min at 1 µs), so no `Duration` is refused or
cut short.

**The timer queue** is a static array of deadlines sorted as they come
(`schedule`): one entry per waker; an earlier deadline of its own is kept
(the later one wakes the task once for nothing, and it registers again),
a later one replaced; ties keep their arrival order; a new head arms the
alarm. `expire()`, in the executor's loop after the alarm, wakes every
entry whose deadline has come and arms the alarm for the new head. Only
task code touches the queue; the ISR sets a flag.

What a program does not use is not linked (`start.gyr`, `start.arm.gyr`):
the executor's loop looks at the queue (`timer_queue`) and at the alarm's
flag before it sleeps (`idle`) only when the tick's or the alarm's handler
is bound, a constant, so a program whose tasks never wait for time has
no queue, no `expire`, no `remove` and no flag in its image (the RP2040
UART echo without the second stage: 1228 bytes on the full executor
before, 948 after, 836 on the micro one). With one waker (`slots()`, an
immediate in `waker.gyr` too) the queue is that waker's one entry:
`schedule` neither searches nor shifts, `expire` empties it, and
`remove`, which nothing calls then, goes (docs/passes.md §9). So the
RP2040's async 500 ms blink is 1108 bytes (1436 before; 924 on the micro
executor) and the gate's rehearsal 2516 without the second stage (3032
before; 2140 on the micro executor). What the full executor still costs
over the micro one in that blink, 184 bytes, is the queue's `schedule`
and `expire` (its one entry: deadline, waker, the alarm armed and
taken), the waker of the task being polled (`CURRENT`, set before each
poll) and the alarm flag's test before the WFI.

### 14.5 Peripheral waits register in the HAL's slots

| wait | slot | handler |
|---|---|---|
| `pin.edge(e)` (RP2040) | `hal.gpio.edge.EDGES[pin]` (32 slots) | `IO_IRQ_BANK0`: each pin whose INTS bits are set fires its slot |
| `pin.edge()` (AVR) | `hal.gpio.edge.EDGE` (one: PCINT0 does not say which pin changed) | `PCINT0` |
| `rx.read()` (RP2040) | `hal.uart.irq.RX`, registered before the interrupt is turned on | `UART0_IRQ` |
| PIO `push`, `pop`, `irq(n)` | `irq0`/`irq1`'s `TXW[sm]`, `RXW[sm]`, `FLAGW[n]` | `PIOn_IRQ_0`: turns off only the sources that interrupted, fires theirs |
| hal.dma's `t.wait()`, `t.done()` (task 37) | `hal.dma.irq.DONE[n]` (`DMA_CHANNELS` slots), registered before the channel's `INTR` bit is tested | `DMA_IRQ_0`: turns off the `INTE0` bits of the channels in `INTS0` and fires their slots (docs/dma.md §4) |
| `timer.after(d)` | the timer queue (§14.4) | the alarm |

A wait registers before it turns its source on, so the interrupt that
follows finds its waiter. On the micro executor every one of these
handlers does what it did (§4, §5, §13: an event polls every task, and
the PIO handlers clear the whole enable register).

### 14.6 The two-waiters check (`src/events.c`, stage `events`)

doc.pdf: "the compiler checks that no event has two waiters at once".
Phase 1 had no such check (§5). It is a pass of its own for both
executors, stage `events` between `checkfree` and `flatten`
(`pass_events`; `gyr ir --after events`), where the registrations are
still calls of `exec.event.register` and the waits still futures:

- **Tasks.** `async fn main`, and every spawn site of every spawned
  function, is a task context; a `#[pool(N)]` context has N instances, a
  dynamic pool many. From each, the pass follows calls and futures (not
  spawns: each spawn found becomes a context of its own), at most
  `EV_MAX_DEPTH` (32) deep and `EV_MAX_WORK` instructions in all (a
  function already on the path is recursion, reported elsewhere). A call
  of a function that cannot matter — neither it nor anything it calls
  registers, spawns, makes a future or stores a reference (`matters`,
  each function's answer kept) — is not followed unless its result is a
  reference or an integer: the plain arithmetic under a task (std.tls's
  field multiplications, docs/tls.md) costs the check nothing.
- **Values.** Every register gets an abstract value: an integer (a
  constant, "the value at place P", or unknown) or a reference (a place:
  a root, a static or a slot of a context's frame, and a path of fields
  and elements whose index is a constant, a value at a place, or
  unknown). A parameter is what the caller passed; a by-value aggregate
  counts as the caller's place (the copy has its contents); `x & K` keeps
  `x`.
- **Stored references.** A reference stored into a place the pass names
  exactly (a field of a task's frame or of a static, an element at a
  constant index) is remembered, joined with every other reference
  stored there (two different ones: unknown), and a reference loaded
  from that place is what was stored; an aggregate copy (`memcpy`) copies
  what its source's places held to its destination's. A reference
  stored, or an aggregate holding one copied, through a place the pass
  cannot name makes every loaded reference unknown (it may have
  changed any of them). The tasks are walked again while a remembered
  place changes (what a task walked later stores may be what an earlier
  one loads), at most `EV_MAX_ROUNDS` (4) times; at most `EV_MAX_MEM`
  (1024) places.
- **Events.** The place passed to `register` is the event: `@GO.waiter`,
  `@hal.uart.irq.RX`, `@hal.gpio.edge.EDGES[main:main.btn.bit]` — a pin
  whose handle is main's `btn`. Pins are claimed once and their handles
  are affine, so two handles never name one pin.
- **Conflicts.** Two registrations of one place (equal paths, or one
  root and an unknown part) conflict when they can be pending at once:
  from two contexts, or from one with several instances unless the place
  is the instance's own (its frame). One task waiting again — in
  sequence, in an async fn it awaits, in two arms of one select — is one
  waiter. A broadcast primitive (Mutex, Watch, PubSub) keeps a set and is
  no such event.
- **Not followed.** A registration whose place the pass still cannot
  name (a reference chosen at run time, `&srcs[i]` of an array of
  structs holding references) is never passed silently: `gyr size
  --events` lists it as `? (a slot the check cannot follow)` and every
  build warns at the wait, `the two-waiters check cannot tell which event
  this wait registers in (a reference it does not follow), so it is not
  checked`; with `--strict-events` it is an error. No program of the
  tree has one.

Errors, at the later registration: `the event E has two waiters: task B
waits for it here, and task A can be waiting for it at the same time; an
event wakes one waiter, so give its waits to one task and hand on what it
sees through a Channel or a Signal (docs/exec.md §14.6)` with a note at
A's; for a pool, `the event E has two waiters: task T runs N instances
(#[pool(N)]), and each can wait for it at once; …`. **`gyr size --events
FILE`** prints each context and its events:

```
task main: 1 instance
task button: 1 instance, spawned at edge.gyr:14:11
  @hal.gpio.edge.EDGES[main:main.$5.bit], waited for at edge.gyr:6:15
2 tasks, 1 wait on events
```

Tests: `test/exec/full/events/` (`err_edge`: two tasks handed one pin;
`err_uart`: two readers of UART0; `err_pool`: `#[pool(2)]` on one Signal;
`err_select`: a select arm on a Signal another task waits for;
`err_stored`: two tasks handed one struct holding a reference to a
Signal, which the pass follows; `ok_stored`: two structs, copied, two
Signals; `warn_unfollowed`: a struct chosen at run time, listed and
warned about; `err_strict`: the same with `--strict-events`;
`ok_sequential`, `ok_channel`, `ok_pins`), `test/exec/err_two_waiters.gyr`
(the micro executor: two tasks on the ATtiny85's one pin change event).

### 14.7 The sync primitives (`std/exec/full/sync.gyr`)

All static, no allocation: `static s: S<…> = S.new()`. A struct of the
standard library declared **`#[sync]`** (the attribute is refused
elsewhere) is a sync type: `S.new()` with no argument is its zero value,
its type taken from where it goes (a static's initialiser), and every
primitive's initial state is all zero; a static of it is mutable (in RAM,
never folded); and its fields are written through any reference to it
(`place_of`, src/check.c) — its fields are private, so only its module's
functions write them. What an ISR may call is `#[isr_safe]` and does its
few stores in a masked section (`cpu.mask()` / `cpu.unmask(s)`), so ISRs
of different priorities and tasks never see half an update; calls.c
(docs/calls.md §2) allows an ISR the immutable static and the
`#[isr_safe]` functions, and refuses everything else (a `Mutex`'s lock).
A wait registers before it tests its condition, so whatever changes the
condition after the test wakes it.

- **`Signal<T>`**: one value, one waiter. `signal(v)` (`#[isr_safe]`)
  replaces any value not yet taken — the latest wins — and wakes the
  waiter; `try_take()`, `signaled()`, `await s.wait()`.
- **`Channel<T, N>`**: a ring of N values. `try_send(v) -> bool`
  (`#[isr_safe]`, any number of producers) gives false when full — the
  value is not sent, and the caller counts it; `try_recv() -> Option<T>`
  (`#[isr_safe]`); `await c.send(v)` waits for room (one waiting sender
  at a time: its slot); `await c.recv()` waits for a value (one
  receiver); `queued()`.
- **`Mutex<T>`**: cooperative, tasks only. `await m.lock()` gives a
  `Guard<T>`, affine: it is given back on every path with `g.release()`
  — its closer, a generic one — and, when the task holding it is
  cancelled, by the cancel glue (docs/async.md §7), so a guard may be
  held across awaits; `m.try_lock() -> Option<Guard<T>>`; `g.value() ->
  &mut T`, the value through the guard that holds it. (Until the async
  lowering closed generic structs, the guard was not generic and the
  value was `m.value(&g)`.) There is no release at a scope's end: an
  affine value is given back by the program on every path, and forgetting
  it is a compile error (doc.pdf's `sock.close()`), so the release is
  where the program says. Waiters are a set: release wakes them all and
  the first polled takes it (lowest waker first, no fairness).
- **`Watch<T>`**: the latest value. `set(v)`, `get()` (`#[isr_safe]`);
  doc.pdf's `await latest.changed()` waits on the Watch itself for a
  value set after the wait began and gives it: what the wait has seen is
  its own (its future's), so every task waiting gets each change. A value
  set between two waits is not waited for; `w.receiver()` gives a
  `Seen<T>` that keeps what it saw between its waits, and `await
  r.newer()` gives a value set after that (a slow receiver skips the ones
  in between). Any number of either.
- **`PubSub<T, N>`**: every subscriber gets every message; the last N are
  kept. `publish(v)` (`#[isr_safe]`) never waits; `p.subscribe()` gives a
  `Subscriber`, `await s.next()`, `s.try_next()`; a subscriber more than N
  behind **lags**: it goes on at the oldest message kept and counts what
  it missed (`s.lost()`). The ring and each subscriber keep their slot
  index beside their u32 count, so no `u32 % N` (a library division on
  AVR) runs; `try_next<u8, 3>` is still some 330 bytes on the ATmega328P
  (four bytes of code to every u32 operation), so the tests' gyr.toml
  raises `[build] mono_budget` to 384, with that reason.

Tests: `std/exec/full/tests/sync.gyr` (each contract), run by `gyr test
std` on the ATmega328P and again on the RP2040 (test/run.sh's
`gyr_test:std_rp2040`); `test/exec/full/watch/` (two tasks on
`latest.changed()`, a receiver, and a guard held in `with_timeout`'s arm
given back by the glue: `got 35`, `got 36`, `receiver 4`, `timeout`,
`guard released, value 7`).

### 14.8 `select` with any number of arms, `with_timeout`, `join`

On the full executor a `select` has up to `EXEC_MAX_SELECT` (16) arms
(docs/async.md §8): the arms are polled in order and the first ready one
wins — arm order is the priority, there is no rotation — and the others
are cancelled with their glue: an affine value a losing arm holds (a
`Guard`) is closed. A losing wait's registration is left in its slot (or
the timer queue) until its event comes, which then polls the task once
for nothing; the two-waiters check makes that slot the task's own. This
is by design: unregistering on cancellation would make every leaf wait
hold its registration as an affine value with a closer (the slot's
address in the waiting task's state, 4 bytes on a Cortex-M part where it
is not a constant, a compare-and-clear on every path the wait completes
by, some 8 to 16 bytes of code a wait site, and a cancel function for
every wait machine a select or `with_timeout` can cancel), and it would
cost that in every program that waits, where the spurious poll costs one
poll of one task, once, when the abandoned event comes (the task finds
its own state moved on, registers nothing and goes back to sleep). A
timer deadline left in the queue is the same: `expire` wakes the task
once. (A cancellation that must undo something — a transfer — has a
closer of its own: docs/dma.md §8.)

`with_timeout(d, fut)` and `join(a, b, …)` are functions of `exec.full`
(`#[intrinsic]`): a future cannot be a parameter's type, so the type
checker types them (`wait_fn`) and the lowering expands them where they
are awaited (`await_wait_fn`): `await with_timeout(d, f)` is a select of
`f` and `timeout_wait(d)` (`timer.after`), giving `Ok(v)` or
`Err(Timeout.Elapsed)`, the loser cancelled; `await join(a, b, …)` (2 to 8
futures) is one await point on all of them (docs/ir.md §2): each poll
polls every one, a done one answering at once, and the point is ready
when all are; the results come as a tuple. Neither is an extra task, and
neither is allowed anywhere but right under an `await`.

### 14.9 Dynamic pools: `#[pool(dynamic, stack = NAME)]`

doc.pdf: "#[pool(dynamic, stack = clients)] on Tier 1+ draws instances
from a named data stack", and "a data stack that backs a #[pool(dynamic,
stack = …)] of task instances holds exactly that one Pool for the
program's life and nothing else, because its slots are freed in any
order". gyr.toml names the stack, `[memory] stacks = { clients = "1200 B"
}`; the data-stack pass pins it in the region for that pool alone
(docs/stacks.md §11.1). Async lowering gives the task one waker and, as
its instances, the stack's bytes cut in states rounded to the part's word
(at most 255: a handle is a byte; on a host 65 535, its handle a `u16`,
docs/async.md §6). A spawn takes the first free instance
(IDLE or DONE) below the stack's top, else moves the top up by one
instance when there is room — the top is stored before the state is
built, so the write hook sees it below the top — else gives `Err(Busy)`.
A task that finishes frees its instance (DONE), in any order; `await h`
joins it as a static slot's (docs/async.md §6), and a handle names its
instance until that is reused. The executor polls the pool's waker by
polling every instance below the top. `gyr size --tasks` prints `task
client: 24 bytes, up to 50 instances of 24 bytes in data stack 0
(#[pool(dynamic)], waker 1, poll client.poll)`; `gyr size --stacks`
prints the pinned stack. The micro executor has no dynamic pools.

### 14.10 Tests and sizes

`test/exec/full/run.sh` (wired into test/run.sh as `exec:full`) measures
the Done lines on every part of its `TARGETS`, the RP2040 and the RP2350,
and locks the outputs in `test/exec/full/expected/` (the projects' own
part's as `NAME.txt`, the other's, built with `--target`, as
`NAME.rp2350.txt`): `size --tasks`, `size --events`, `stack`, `timing`
and the profiled runs of three, idle, the storm, the server and select:

- **doc.pdf's "3 cooperative tasks + 2 ISRs"** (`three/three.gyr`: a blink,
  a sensor whose edges the program's `IO_IRQ_BANK0` handler counts into a
  `Channel`, a console echoing what its `UART0_IRQ` handler puts into
  another; main sets up, spawns and returns): **2472 bytes of flash on the
  RP2350**, the plan's part, and 2696 on the RP2040 with the 256-byte
  second stage (2440 without), against ≤ 3072 for every part in the
  script's `TARGETS` (one word to add a part); 128 bytes of RAM on both,
  the four tasks' states 27; `three.run.sim` runs it two
  seconds (five edges, "hello\n" echoed) and the profile agrees with
  `gyr stack` and `gyr timing`;
- **the idle test** (`three/idle.gyr`, ten seconds of a 1 Hz blink):
  asleep 99.988 % of the time on the RP2040 and 99.989 % on the RP2350;
  the three tasks' run 99.938 % and 99.941 %;
- **the Channel storm** (`storm/`): 400 interrupts at irregular spacing,
  with bursts 4 µs apart against a consumer that takes 30 µs per item, 8
  items of room: `produced 400 consumed 341 rejected 59 out of order 0`;
- **the server** (`server/`): 50 clients spawned from the 1200-byte
  stack `clients`, each finishing after an LCG's time (seed 12345), so
  freed in an order nobody chose; then 50 more into the freed instances,
  then one joined by its handle; the write hook silent;
- `select/` (three and five arms with cancellation, `with_timeout`,
  `join`), `m328p/` (the engine on the AVR simulator), `events/`, the
  errors `server/err_pools.gyr`, `micro/err_dynamic.gyr`,
  `badstd/err_std.gyr`, `tick/err_tick.gyr`; `test/ir/exec_full.gyr` (the
  built-ins); `test/thumb/check_fused.gyr` (a Thumb backend bug the edge
  handler found: a fused u8 check tested its sum in place). And
  `test/cm_corpus.sh` runs every Phase 1 async program of the suite on the
  RP2040, which now means on the full executor, against the AVR's
  expectations and log lines.

### 14.11 Errors

| error | at |
|---|---|
| `[std] exec must be "full" or "micro" …`, `[std] tick must be …`, `unknown key 'K' in [std]; expected exec or tick` | gyr.toml |
| `[std] tick: the full executor counts the part's 1 µs timer …`, `[std] tick: the micro executor's tick is an alarm every tick …`, `[std] tick: the atmega328p at 16000000 Hz counts Timer0's overflow …` | gyr.toml's tick (§14.4) |
| `the event E has two waiters: …` | the later registration (§14.6) |
| `the two-waiters check gives up: this program needs more than … (N)` | where the limit is hit |
| `the two-waiters check cannot tell which event this wait registers in …` (a warning; an error with `--strict-events`) | the wait (§14.6) |
| `a select with K arms; the full executor polls at most EXEC_MAX_SELECT (16)` | the select |
| `the program needs K task slots, more than the full executor's EXEC_MAX_WAKERS (32) ready bits; …` | the task |
| `#[pool(dynamic, stack = …)] on async fn G needs the full executor, …` | the spawn |
| `no stack 'S' in gyr.toml: …`, `the stack 'S' holds the pool of async fn F already; …`, `#[pool(dynamic)] names the stack its instances come from: …`, `the stack 'S' holds no #[pool(dynamic, stack = S)]: …` | the attribute (docs/stacks.md §11.1) |
| `the pinned stack of async fn G's pool holds N bytes, less than one instance (M bytes)` | the function |
| `#[sync] is for the standard library's sync primitives; …`, `S.new() takes its type from where it goes, …` | the attribute, the call |
| `with_timeout waits for a future (an async call), not T`, `join waits for 2 to 8 futures, not N` | the argument, the call |
| `W belongs to the full executor, which this program does not run` | the built-in |
| `exec.full's F waits on a waker of the full executor, and core N's program runs the micro executor: …` | the awaited call of an async fn of `exec.full` in a program on the micro executor (docs/cores.md §2) |

## 15. Priority executors (Phase 2, task 35)

doc.pdf, "Concurrency": "Priority is an attribute, not an executor you
write. `#[executor(priority = high)] async fn motor()` places that task
on a second executor that the compiler creates inside the software
interrupt the manifest names; `spawn motor()` lands there. Up to three
levels; each level's stack adds to the worst-case analysis because they
nest." Thread mode runs `exec.full.run` (§14.3) with the tasks of the low
level; a priority executor runs in the handler of a software interrupt,
so it preempts thread mode and every lower executor, and the device
interrupts preempt it. The async lowering of a task does not change;
what changes is which ready mask its waker is in and who polls it.

| module | file | what |
|---|---|---|
| `exec.full` | `std/exec/full/prio.gyr` | `run_high`, `run_mid`: the executors' handlers |
| `exec.full` | `start.arm.gyr` | `clock_start` gives the executors' interrupts their priorities; `timer_queue_top` |
| `exec.event` | `waker.gyr` | `prio`, `take_level`, `poll_level`, `pend_top`, `levels_start`, `top`; `current`, `lock`, `unlock`, `queue`; `alarm_fired` pends the highest executor |
| `exec.event` | `clock.arm.gyr`, `clock.gyr` | `exec_ceiling`: the highest executor's priority (0 on AVR) |
| `hal.cpu` | `cpu.gyr` | `mask_to(priority)`, `unmask_to(s)` |

### 15.1 The attribute and the levels

`#[executor(priority = low | mid | high)]` on an `async fn` places the
tasks a `spawn` of it starts on that level's executor: `low` (also
without the attribute) is thread mode's, `mid` and `high` are the two
priority executors, high above mid. Three levels, no more. An async fn
awaited (not spawned) runs on its caller's executor whatever its
attribute says. The front end reads the levels a program names from the
attribute on the async fns of its own modules (the standard library
names none) when it loads the full executor (`driver.c`,
`exec_levels_of`, into `program.exec_levels`: bit 1 high, bit 2 mid);
`calls_check` checks every attribute (§15.9) and the statics two levels
share (§15.5). `ir_func.exec` is a task function's executor (0 thread
mode, 1 high, 2 mid; ir_lower reads the attribute) and, on `run_high` and
`run_mid`, the executor they run.

### 15.2 Where each executor runs: the manifest's EXECUTORS

A part's manifest names the software interrupt of each priority executor
(`EXECUTORS: [Executor; N]`, docs/manifest.md §21), the high one first:
on the RP2040 and the RP2350 the high executor runs in **PendSV** at
NVIC priority 0x40 and the mid one in **SPARE_IRQ_0** (an NVIC line no
peripheral drives: IRQ 26 of the RP2040, IRQ 46 of the RP2350, which a
program raises through `NVIC_ISPR`) at 0x80. The device interrupts keep
their reset priority, 0, above every executor, so a priority task never
holds off an ISR; thread mode is below them all. An AVR part names no
EXECUTORS and has one level (doc.pdf: "a part without one gets one level,
and the error says so").

`pass_reach` binds `exec.full.run_high` (and `run_mid`) as the handler of
EXECUTORS[0] (and [1]) when the program names that level, as it binds a
library's `#[isr]` (`IRF_ISR`, `vector` the manifest's name, `exec` the
executor); a program that binds the vector itself gets the two-handlers
error. The startup's part is `clock_start`, the first thing `run` does:
under `if event.prio()` it calls `event.levels_start()`, which async
lowering expands into whole-word stores to the System Control Space —
`SHPR3` with the priority in PendSV's byte, or the `NVIC_IPRn` word of
the interrupt and its `NVIC_ISER` bit — the other bytes of each word at
their reset 0 still (nothing of the program has run). `prio()` is folded
at lowering like `exec_full()` (§14.1), so a program without priority
executors gets the IR it got before they existed: no store, no lock, no
size (test/rp2350/run.sh and bench/size.sh unchanged).

### 15.3 Executor instances: wakers, ready masks, wake routing

Wakers stay one numbering for the program (§14.3: every static slot, then
every dynamic pool; at most `EXEC_MAX_WAKERS` = 32 in all), so a waker
slot (`register`, `fire`) and a waker set (`me()`, `wake_set`) work across
executors unchanged. Each executor *instance* is the set of its tasks'
wakers and a ready mask of its own, as wide as its highest waker needs:
`@exec.ready` (thread mode's, as before), `@exec.ready.high`,
`@exec.ready.mid`. Async lowering keeps them in `ctx.inst[e]` (`mask`,
`rdy`) for `e` < `EXEC_MAX_LEVELS` = 3 and expands the built-ins with the
executor as an operand:

| built-in | meaning | expanded |
|---|---|---|
| `wake_bits(m)` | each executor's bits of `m` into its mask; a priority executor whose bits are there is pended | an `atomic_or` per executor; then `ICSR = PENDSVSET` (PendSV) or `NVIC_ISPRk = 1 << n` (interrupt n), behind a test of the bits when `m` is not a constant |
| `take_ready()` | thread mode's mask, with interrupts masked | as in §14.2 |
| `take_level(e)` | executor `e`'s mask, and 0 left | one `atomic_swap` (an interrupt may set bits at any time) |
| `poll_level(e, m)` | for each of `e`'s wakers whose bit `m` has, in waker order: `set_current(w)`, then waker `w`'s poll | a chain of bit tests |
| `exec.full.poll(j)` | waker `j`'s poll when `j` is thread mode's | nothing for another executor's waker |
| `pend_top()` | pends the highest executor the program has | one store |
| `levels_start()` | the priorities and enables of §15.2 | stores |
| `top()` | the highest executor (1 high, else 2 mid) | an immediate |
| `prio()` | whether the program has priority executors | a constant at lowering |

A wake is so routed by the waker alone. From an ISR, the pended executor
runs when the ISR returns (tail-chained, before thread mode or a lower
executor resumes); from thread mode or a lower executor, at once — a low
task that signals a high one is preempted by it inside the `signal`;
from a higher executor, when that one returns. A spawn writes the slot
and calls `ready(k)` (`wake_bits(1 << k)`), so a low task spawning a high
one runs it at once, and a high task spawning a low one leaves it ready
for thread mode. A `#[pool(N)]`'s slots and a dynamic pool's one waker
belong to their async fn's executor.

**The handlers** (`prio.gyr`): `run_high` keeps the waker of the task it
preempted (`event.current()`), expires the timer queue when it is the
highest executor, then takes its mask and polls until the mask is empty
(`take_level` / `poll_level`), sets the kept waker back and returns. So
`CURRENT` stays one byte: executors nest last in, first out, and each
gives back what it found. `run_mid` is the same for executor 2.

**Time.** One queue and one alarm serve every executor (§14.4). Its
users are tasks of any level, so `schedule` runs in `event.lock()`'s
section (timer.after calls `event.queue(at)` where `prio()`), and so does
`expire`; the alarm's handler sets the flag and, where `prio()`, pends the
highest executor (`alarm_fired` → `pend_top`), whose handler expires the
queue at once (`timer_queue_top`) — a high task's deadline does not wait
for thread mode, which then leaves the queue alone (`timer_queue` does
nothing where `prio()`). A priority task's `with_timeout`, `select` and
`join` lower as in §14.8.

### 15.4 Masking

The sync primitives' masked sections stay `cpu.mask()` (PRIMASK): ISRs
call their `#[isr_safe]` halves, and PRIMASK holds off every executor
too. What only tasks touch — the timer queue and the `Mutex` — needs to
be safe against a higher executor alone: `event.lock()` is
`cpu.mask_to(exec_ceiling())`, the highest executor's priority (0x40),
and `event.unlock(s)` gives it back; without priority executors both
fold to nothing. `hal.cpu.mask_to(p)` on ARMv8-M Main is `mrs rd,
BASEPRI ; msr BASEPRI_MAX, rp` (it only raises), so the device
interrupts above `p` stay live while a task holds the queue;
`unmask_to(s)` is `msr BASEPRI, rs`. ARMv6-M has no BASEPRI: there both
are `mask`/`unmask` (PRIMASK), as on AVR (SREG, `cli`).

### 15.5 What crosses levels

- **Signal, Channel, Watch, PubSub** between levels are the normal case:
  their stores are masked sections and their waits register in a slot
  or a set, so a wake from any level reaches the waiter's executor. The
  two-waiters check (§14.6) is unchanged: it does not care who preempts.
- **Mutex**: its flag and waiters change in `event.lock()`'s section
  (`take`, `try_lock`, `release` where `prio()`). A high task that awaits
  a Mutex a low task holds suspends and is woken by the release, which
  pends its executor: no deadlock (test/exec/prio/cross.gyr, the low task
  holding it across a 2 ms wait). The inversion is bounded by the low
  task's hold plus what the mid level runs meanwhile; there is no
  priority inheritance.
- **Plain statics**: a higher executor preempts a lower one anywhere, so
  a `static var` of the program that tasks of two levels touch is an
  error, as an ISR's is (`calls_check` §6, docs/calls.md): each level is
  what its tasks reach through calls, awaits and spawns of tasks of its
  own level (low from main, high and mid from their async fns). Share an
  `Atomic<T>`, a `Critical<T>` or a sync primitive. The standard
  library's statics are its own (the executor's are under
  `event.lock()`, `CURRENT` saved and given back).
- **Data stacks**: each priority executor is a context of its own
  (docs/stacks.md §3.3): a function that declares a growing array cannot
  run both in thread mode's tasks and in a priority executor's (the
  error names "the high executor's tasks"); a high task's own arrays are
  placed apart, and the stacks' need adds one task poll per executor.
- **FPU**: a high task may use f32; the core's lazy stacking keeps the
  interrupted FP context, and in an FPU image `gyr stack` counts every
  exception frame as 108 bytes (docs/stack.md §10.1; test/exec/prio/fp.gyr).
- **The micro executor** has one level: the attribute needs the full
  executor (§15.9).

### 15.6 Latency

What bounds the time from an interrupt to the first action of the high
task it wakes: the exception entry (15 cycles on the M0+, 12 on the M33),
the ISR's own cycles (`gyr timing`), the tail-chain into PendSV (11, 6),
`run_high`'s path to the task's poll and the poll's path to the action,
a device interrupt of the same priority that may come first, the longest
section the interrupted code masks (PRIMASK: an atomic on the M0+, a
sync primitive's few stores; on the M33 a BASEPRI section does not hold
off the ISR but does hold off PendSV), and, on a cold cache, the XIP
misses of the lines that run (48 cycles each, docs/stack.md §10).
`gyr timing` gives the ISR's cycles; it cannot bound `run_high` (its
loop runs until its mask is empty), so the bound of a program is
derived in its test from these parts and measured: test/exec/prio's
motor.gyr (high task under a spinning one) answers each edge in 218..220
cycles on the RP2040 and 192..193 on the RP2350, three.gyr (with the mid
level counting) in 267..274 and 235..236, against the 350 of
motor.run.sim's derivation; spin.gyr, the same program without the
attribute, never answers.

### 15.7 What the reports show

Where the program has priority executors: `gyr size --tasks` adds each
task's executor (`executor low|mid|high`) and the executors with their
vectors and priorities on the last line; `gyr size --events` each
task's executor; the IR dump `, executor high` on a task line;
`gyr check --manifest` the EXECUTORS table; `gyr stack` one block per
executor handler and the priorities (docs/stack.md §10.3).

### 15.8 Tests and sizes

`test/exec/prio/` (golden cases, and `run.sh`, wired as `exec:prio`, on
the RP2040 and the RP2350): `motor.gyr` (`--tasks`), `motor.run.sim` and
`motor_rp2350.run.sim` (each edge after the warm-up answered within 350
cycles: the derivation is in the script), `spin.gyr`/`spin.run.sim` (no
answer without the attribute), `three.gyr` (`--events`; `three.run.sim`,
`three_rp2350.run.sim`: an edge during the mid task's count), `cross.gyr`
(spawn both ways, with_timeout, a growing array and a Channel in a high
task, the Mutex inversion; `cross.run.sim`), `fp.gyr` (`gyr stack` of an
FPU image), `nest/nest.gyr` (`gyr stack` of the worst nesting, three
levels and a device interrupt; `nest.run.sim`), the errors `err_level`,
`err_form`, `err_micro`, `err_avr`, `err_static`, `err_stacks`,
`err_vector`; `test/ir/exec_prio.gyr` (the built-ins before expansion),
`test/ir/exec_prio_wake.gyr` (a wake across executors after the passes).
`run.sh` prints each edge's cycles, checks nest.gyr's watermark (368
bytes on both parts) at most 8 bytes below gyr stack's bound (376),
locks `gyr stack` and the profiled runs in `expected/`, and measures
the cost of the one high task: motor.gyr against spin.gyr, 232 bytes of
flash and 4 of RAM on the RP2040 (1428 against 1196), 224 and 4 on the
RP2350 (1200 against 976). `test/thumb_corpus.sh` compares every priority
program's watermark with its bound.

### 15.9 Errors

| error | at |
|---|---|
| `#[executor(priority = X)]: there are three executor levels, low (thread mode, the default), mid and high` | the attribute |
| `#[executor] names a task's level: #[executor(priority = low \| mid \| high)]` | the attribute |
| `#[executor] places an async fn's tasks on an executor; fn F is not async` | the attribute |
| `async fn main is the first task of thread mode's executor; …` | the attribute |
| `#[executor(priority = L)] needs the full executor, and this program does not run it (the micro executor has one level): …` | the attribute |
| `#[executor(priority = L)]: P names no software interrupt for the L executor (EXECUTORS in its manifest, …), so it runs one level` | the attribute |
| `static var 'S' is touched by tasks of two executors, A (task T) and B (task U), through F; …` | the use |
| `vector V has two handlers: F, and the high executor's exec.full.run_high, …` | the program's handler |
| `'F' declares the growing array 'X' and runs both in main and in the high executor's tasks: …` | the function (docs/stacks.md §3.3) |
| `W belongs to the priority executors, which this program does not have` | a built-in of §15.3 reached without them |

### 15.10 For task 36 (one executor per core)

An executor instance is declared by async lowering from the tasks it
places there (`ctx.inst[e]`: the wakers' mask and the ready-mask static,
named `exec.ready`, `exec.ready.high`, `exec.ready.mid`), and every
built-in that touches a ready mask takes the instance as an immediate
operand (`take_level(e)`, `poll_level(e, m)`) or routes by the waker's
instance (`wake_bits`). A core block compiled as its own program gets
its own async lowering, so its thread-mode executor is that program's
instance 0. What is still one per program: the waker numbering, the
timer queue (`@exec.tq_when`, `@exec.tq_who`, `QUEUED`, `FIRED`) and its
alarm, and `CURRENT` (saved and given back by each priority executor,
which is right for executors that nest on one core and wrong for two
cores sharing a program).

Task 36 (docs/cores.md) compiles each core block as its own program. A
block of statements runs no executor: what its lowering sees of the
executor is nothing (`exec_full()`, `prio()` and `executor()`, below, fold
to false there, and its `.block()` loops latch no events, docs/async.md
§10). A block of the item form (`core 1 { async fn main() … }`,
docs/cores.md §1) runs one of its own, as core 0 does: its program's
lowering gets that program's executor facts (`cores_exec`), so async
lowering makes its instances, and what was still one per program above
is one per core, because each core's program is a program — its waker
numbering, its timer queue (the queue statics are the async lowering's,
each program's; `QUEUED`, `FIRED` and `CURRENT` are the standard
library's, of which ir_link keeps a copy per program), its alarm (TIMER's
alarm 3 for core 1, through the manifest's `CORE_VECTORS` and its hooks'
`hal.cpu.core_number()`, docs/manifest.md §23) and its `CURRENT`. Each
core's PendSV and SPARE_IRQ_0 are its own NVIC's, so its priority
executors are its program's (`program.core_levels`), their handlers
dispatched by core where both programs bind them (docs/thumb.md §16.2).
Either core's executor, full or micro, is woken by the other through its
own SIO FIFO interrupt (`sync.wake`, docs/cores.md §5).

`exec.event.executor()` (`waker.gyr`, `#[intrinsic]`): whether the program
runs an executor at all (async fn main, on either one), folded like
`exec_full()` — sync's Spsc arms its wake only where one runs.

## 16. On a host (Phase 4, task 81)

A host program's `async fn main` runs on the full executor of §14,
unchanged: the same `run`, the same wakers, ready mask and timer queue,
the same async lowering. What a host changes is underneath, in the host
family's files (docs/manifest.md §19: `NAME.host.gyr`, beside a part's
`NAME.arm.gyr`), because a host has no interrupt to end a sleep:

| module | file | what |
|---|---|---|
| `exec.event` | `event.host.gyr` | event.arm.gyr's statics and names; `spin` without a masked section; `main_end` |
| `exec.event` | `clock.host.gyr` | `now()`: the monotonic clock in µs (`os.clock`, docs/os.md §6), cut to u32; `alarm(at)` a deadline kept in statics, `alarm_due()`, `alarm_wait_us()` |
| `exec.full` | `start.host.gyr` | `clock_start`: the wake source opened; `timer_queue`; `idle`: the wait in the wake source |
| `hal.timer.tick` | `tick.host.gyr` | `TICK` = 1 µs, `wanted()`; no handler |
| `hal.timer` | `timer.host.gyr` | `after(d)`: the full executor's deadline, and where no executor runs the thread asleep for `d` (`os.clock.sleep`); `delay(d)` asleep too |

- **Selection.** On a host the driver loads `exec.full` for `async fn
  main` (`front_end`, src/driver.c). The micro executor counts the ticks
  of a part's timer interrupt, which a host does not have, so `--exec
  micro` or `[std] exec = "micro"` with a host is an error saying so;
  priority executors (§15) are refused by `calls_check` (a host's
  manifest names no EXECUTORS). The x86-64 backend runs it as the AArch64
  one does (task 69, docs/x64.md §6.1), and on windows-x86_64 its wake
  source is an I/O completion port (task 92, docs/windows.md §5.2).
- **The clock.** `now()` is `CLOCK_MONOTONIC` in microseconds (the
  manifests' `clock_gettime`), so `ticks_of(d)` is `d / 1.us() + 1` as on
  a Cortex-M part and the queue's wrap-safe u32 deadlines wrap every 71.6
  minutes; a longer wait goes in steps of 2³⁰ ticks (§14.4).
- **The alarm** is no interrupt: `alarm(at)` keeps the deadline (and
  raises the alarm at once when it has come); each round's `timer_queue`
  calls `alarm_due()`, which raises it when it has come, then expires the
  queue on the flag as on a part.
- **The sleep.** When the ready mask is empty, `idle` asks the clock for
  the time to the armed deadline (`alarm_wait_us`: µs, 0 when it has come,
  −1 with none) and blocks in the host's wake source (`os.wake.wait`,
  docs/os.md §3: kqueue on macOS, io_uring on Linux, or epoll where a
  build chooses the fallback, §3.4) with it as the
  timeout (on io_uring an `IORING_OP_TIMEOUT` in the sleep's own
  submission); the wake source sets the ready bits of the tasks whose
  operations completed. So an idle program is blocked in `kevent`,
  `io_uring_enter` or `epoll_pwait`, not spinning: `test/os/idle.gyr` sleeps a second in
  `hal.timer.after` and must use under 20 ms of CPU time (it uses about 10
  µs on an M-series Mac and in the arm64 container).
- **The end.** A host's process ends: when `async fn main` returns, the
  hook `exec.event.main_end()` — which async lowering calls where main's
  task finishes, after its `wake()` (docs/async.md §6), and which only the
  host's `exec.event` declares — calls `hal.host.end(0)` (the IR's `exit`;
  in a thread program its thread's end, docs/threads.md §2), the other
  tasks ending with the process, as a plain `fn main`'s return ends it; and when
  the ready mask is empty, no deadline is queued, no operation is
  in flight in the wake source and the program handles no signal (`hal.host.HANDLED`, docs/os.md
  §10), nothing can make a task ready again, and `idle` ends the
  process with status 0 (where a part sleeps for good: the simulator's
  `expect stop sleep`, which test/host_corpus.sh reads so). Both go
  through `exit`, so a `gyr run --statics` image writes its statics
  first (docs/host.md §9.1).
- **What wakes a task.** Another task (`wake()`, `ready()`, `fire()`,
  the sync primitives, all §14.3's), a deadline, a descriptor's
  readiness through the wake source, and a signal's handler: on a host
  an ISR is an `#[isr(SIG)]` fn (docs/host.md §16), which may call the
  `#[isr_safe]` `wake()`, `fire()` or a `Signal`'s `signal()`. In such a
  program `cpu.cli()`/`cpu.sei()` and `mask`/`unmask` block and let
  through the handled signals, so `run`'s test of the ready mask is made
  with them blocked and the wake source lets them through for its wait
  alone (docs/os.md §3.2a): no wake is lost between the test and the
  sleep, as `cli ; wfi` loses none on a part. In a program that handles
  none they are empty. `event.tick()` and `event.change()` exist so that
  the shared files check, and do nothing anyone waits on.

`.block()` on a host polls the future in a loop as anywhere (§3.3); a
descriptor's wait there blocks on the spot (`os.wake.arm` without an
executor, docs/os.md §3.1), and so does `hal.timer.after(d)`, which has
no tick to count on a host: its host file sleeps the thread for `d`
(test/os/sleep.gyr). So a plain `fn main` and `gyr test` use std.os's
async calls and timer waits without spinning.

Tests: test/os/ (docs/os.md §8: `echo.gyr`, `idle.gyr`, `ticks.gyr`,
`sleep.gyr` on every host where they run, linux-x86_64's in
GYR_CONTAINER_AMD64 with `--wake epoll`), test/host_corpus.sh's programs with
`async fn main` (docs/host.md §12).
