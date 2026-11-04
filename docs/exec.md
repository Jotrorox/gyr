# The micro executor — the specification of `std/exec/micro`, and of what the compiler does for it

This file is the spec of Phase 1's executor (task 18): the micro executor
that runs `async fn main` on a part, written in Mote in
`std/exec/micro/micro.mt`; the HAL modules it needs (`hal.timer`'s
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
  library as if a file imported it (`driver.c`, `front_end`). Without a
  device nothing is loaded and `mote build` reports that the executor is
  missing; `mote ir` and `mote check` work as before.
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
comes. `test/exec/block/`: `after.mt` + `after.run.sim` (PB0 toggles
after every `timer.after(500.ms()).block()`, at the ticks its comment
derives), `edge.mt` + `edge.run.sim` (`btn.edge().block()` after
`pcint.enable(btn)`: one toggle per press), `err_executor.mt`.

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
  needs, so the short waits keep their size (`test/exec/accept.mt`: one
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
  wait to its 65 918th tick, `hour.mt` shows the four-byte count.)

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
- **`power.reset() -> never`**: the watchdog in reset mode with its
  shortest timeout (16 ms), then a loop.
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
- **`#[trap] fn on_trap(t: Trap)`**: doc.pdf's optional hook. The trap
  handler calls it after writing the reserved word and before starting
  the watchdog, with the word as its `Trap` (a two-byte struct, passed by
  value in `r25:r24`, docs/avr.md §5, §7). It is an entry point, there
  is at most one, it takes `hal.power.Trap` and gives nothing back, and it
  must not trap itself: it is `#[checkfree]` (docs/passes.md §6).

## 7. The HAL modules

| module | file | what | parts |
|---|---|---|---|
| `exec.micro` | `std/exec/micro/micro.mt` | `run`, `slots`, `poll` | ATtiny85 |
| `exec.event` | `std/exec/event/event.mt` | `pending`, `wake`, `ready`, `ticked`, `changed`, `spin` (§3.3) | any with `GPIOR0..2` |
| `hal.cpu` | `std/hal/cpu/cpu.mt` | `cli`, `sei`, `cpu_sleep`, `boot`, `bound` | any |
| `hal.timer` | `std/hal/timer/timer.mt` | `delay(d)`, `after(d)` | any |
| `hal.timer.tick` | `std/hal/timer/tick/tick.mt` | `TICK`, the `TIMER0_OVF` handler, `wanted()` | any with `TIMER0_OVF` |
| `hal.gpio` | `std/hal/gpio/gpio.mt` | `input(pull = Pull.Floating)`, `edge(e = change)` (and task 15's) | any with port B |
| `hal.gpio.edge` | `std/hal/gpio/edge/edge.mt` | the `PCINT0` handler of `edge`, `wanted()` | any with `PCINT0` |
| `hal.pcint` | `std/hal/pcint/pcint.mt` | `enable(i, edge = change)`, `disable(i)` | ATtiny85 |
| `hal.power` | `std/hal/power/power.mt` | `sleep`, `reset`, `wake_cause`, `Cause`, `Trap`, `Reason` | ATtiny85 |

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

So `async fn main` runs on the ATtiny85 only in Phase 1 (the executor's
Timer0, sleep and interrupt registers have other names on the ATmega328P:
`TIMSK0`, `SMCR`); writing those modules per part is Phase 2 work.

## 8. Sizes

- **The acceptance program** (`test/exec/accept.mt`: async main toggles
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
  (docs/avr.md §6.1). `test/exec/accept.mt` locks the number (its
  golden).
- **doc.pdf's Tier 0 example** (`test/exec/tier0/tier0.mt`, verbatim):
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

`test/exec/`: `accept.mt` (the size golden) and `accept.run.sim` (the
button pressed at 100 ms, bouncing at 104/112 ms, released at 300 ms and
pressed at 500 ms; the relay toggles exactly twice, at the cycles its
comments derive), `tier0/` (doc.pdf's example verbatim, `--strict-timing`,
and its run: one toggle for one press), `budgets.mt` (doc.pdf's two
handlers within their budgets, `--strict-timing`), `err_sense.mt`
(`edge = falling` and `edge(rising)` refused with the suggestion),
`err_edge_unarmed.mt` (`accept.mt` without `pcint.enable(btn)`, and a
`gpio.edge(pin)` wait: refused, each with its pin),
`names.mt`, `err_names.mt` (the manifest's names through the device
prelude), `trap/wake.mt` + `wake.run.sim` (an overflow traps, the
watchdog resets the part, the reserved word holds the overflow code, and
`wake_cause()` reports it), `trap/hook.mt` + `hook.run.sim` (the
`#[trap]` hook runs before the reset), `trap/err_hook.mt`.
`m328p/` (a synchronous `hal.gpio` and `hal.timer` program checks on the
ATmega328P; `hal.pcint` and `async fn main` there are one error each).
`block/` (`.block()` without the executor, §3.3), `long/` (waits past the
two-byte count, §4), `err_wake.mt` and `err_wake_adc.mt` (`wake_on`
checked, §6), `timeout.mt` + `timeout.run.sim` (the select that stands
for `with_timeout`, §11), `conc.mt` (doc.pdf's `main` with its spawn as a
statement, docs/async.md §6).
`test/sim_corpus.sh` builds and runs every `async fn main` program of the
suite on the executor. `test/types/` has the language support of §2
(`ok_default_param`, `ok_autoborrow`, `ok_unit_ratio`,
`ok_intrinsic_std` and their `err_` halves), `test/opt/libisr/` the
binding rule of library handlers, `test/ir/exec.mt` the built-ins.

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
| `async fn main runs on the micro executor, std's exec.micro, which was not loaded …` | `mote build` |
| `.block() on G, a wait on the micro executor's events, is allowed only outside an executor, …` | the block (§3.3) |
| `.block() on a wait for time needs the tick started, and the manifest of D has no fn tick_start()` | the program's first such `.block()` (§3.3; test/exec/notick) |

## 11. Not in Phase 1: `with_timeout` and `join`

doc.pdf, "Concurrency": "join(a, b) and with_timeout(d, fut) are plain
functions. All of them lower to nested states, never to extra tasks; on
the micro executor select is limited to two arms and with_timeout to a
single wait", and its Tier 2 server writes `while let Ok(req) = await
with_timeout(10.s(), http.read_request(…))`. Neither is in Phase 1: the
standard library has no `with_timeout` or `join`, so a call is `'with_timeout'
is not defined`. Both take futures as arguments, which the Phase 1 async
lowering does not support (docs/async.md §14: a future as a parameter),
so they cannot be written in Mote yet, and the compiler has no built-in
for them. On the micro executor `with_timeout(d, wait)` is a `select` of
the wait and `timer.after(d)`, and that is what a program writes:

```
let pressed = select {
    _ = btn.edge() => true,
    _ = timer.after(2.s()) => false,
}
```

(`test/exec/timeout.mt` and `timeout.run.sim`: a press within 2 s, and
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
  (§2), and `wait()` on `Atomic<bool>` (docs/async.md §9);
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
  `test/ir/unwrap.mt`, `test/calls/ok_isr_safe.mt`.
- A method an Atomic or a Critical does not have is an error that lists
  the ones it has (`Critical<u16> has no method 'frobnicate' (it has get
  and set)`, `test/types/err_critical_method`); so is an associated
  function other than `new`. A Pool's are the same (docs/bytes.md §5).
- **`Queue<T, N>`** is not in Phase 1: doc.pdf's Phase 1 summary lists
  "the ISR/Atomic/Critical model" and no queue, and the standard library
  has no `Queue`, so a use is `'Queue' is not defined`.
