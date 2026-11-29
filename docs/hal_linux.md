# The hosted HAL — the specification of `hal.linux` (`std/hal/linux/`)

Phase 4, task 80. The plan: "hal/hosts/linux/hal.gyr implements hal.traits
on character devices: Pin over /dev/gpiochipN with the
GPIO_V2_GET_LINE_IOCTL family, SpiBus over /dev/spidevX.Y with
SPI_IOC_MESSAGE, I2cBus over /dev/i2c-N with I2C_RDWR, UartTx/UartRx over a
tty, each async over io_uring where the kernel supports the operation and
thread.blocking where an ioctl cannot be submitted. The capability set for
a Linux host says os, mmu, threads, no exact-timing, no programs, so the
SHT40 and SSD1306 drivers build and the DHT22 and WS2812 drivers are refused
by name." Tested without a Pi against gpio-sim and i2c-stub; the real
sensor on a Raspberry Pi is deferred (§7).

The HAL is `hal.linux`, not a file of `std/hal/hosts/`: that directory
holds host manifests and nothing else (docs/host.md, its introduction). It
is Gyr code over std.os (docs/os.md) and the host manifest's system calls;
the compiler gains nothing for it but the manifests' `sys_ioctl` (§2).
When the code and this file disagree, the code is wrong, or this file is
changed first, in the same commit.

| piece | where | § |
|---|---|---|
| the capability set's refusals | `src/deps.c` (`caps_of_host`, docs/deps.md §7) | §1 |
| `sys_ioctl` | `std/hal/hosts/linux_aarch64/syscalls.gyr`, `linux_x86_64/syscalls.gyr` (docs/host.md §9) | §2 |
| the ioctl call, `ioc`, the trait `Ioctl` and `Spot` | `std/hal/linux/linux.gyr` (`hal.linux`) | §2 |
| an ioctl on a thread of its own | `std/hal/linux/offload/` (`hal.linux.offload`) | §2.2 |
| `OutputPin`, `InputPin`, `SpiBus`, `SpiError` | `std/hal/traits/traits.gyr` | §3, §5 |
| GPIO lines | `std/hal/linux/gpio/` | §3 |
| I2C adapters | `std/hal/linux/i2c/` | §4 |
| SPI devices, ttys | `std/hal/linux/spi/`, `std/hal/linux/tty/` | §5 |
| the tests | `test/hal_linux/` | §6 |

## 1. The capability set

A Linux host's set is its manifest's `CAPS` (`hal.host.HostCaps`) as
`caps_of_host` writes it (docs/deps.md §7): `ram = 256 MB` (the data
stack's reservation), `fpu32`, `fpu64`, `simd`, `datastacks`, `mmu`, `os`,
`threads`, `net`, `fs`. `HostCaps` has no `exact_timing` and no `programs`:
no host has either (a process is preempted, and there is no program
engine), so a package that requires them is refused by name at its `use`,
with the set printed:

    err_caps.gyr:8:5: error: package 'dht22' cannot be used on the linux-aarch64: it requires exact-timing, and the linux-aarch64 does not have exact-timing (it has: ram = 256 MB, softfloat, softfloat64, fpu32, fpu64, simd, datastacks, mmu, os, threads, net, fs)
    err_caps.gyr:10:5: error: package 'ws2812' cannot be used on the linux-aarch64: it requires programs | exact-timing, and the linux-aarch64 has none of them (…)

Gyr has no DHT22 or SSD1306 driver: the golden (`test/hal_linux/err_caps.gyr`)
refuses `dht22`, a stand-in package beside it whose `requires` is
`["exact-timing"]` (the DHT22's one-wire protocol is timed by the
processor), and std's `ws2812` (`programs | exact-timing`); std's `sht40`
(`hal.I2cBus` only) is accepted in the same program. The SSD1306 half of
the plan's sentence waits for that driver. No manifest changed for this:
the check was there (task 68); the golden is new.

## 2. The ioctl layer

`sys_ioctl(fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno>` is a
wrapper of both Linux manifests' existing `ioctl` entry (three words: the
descriptor, the request, the argument). `arg` is the address of the struct
the request names, `hal.host.addr_of(&s)`, a number the kernel reads or
writes through, as io_uring's buffers are (docs/os.md §3.4), or an integer
(I2C_SLAVE's address). `hal.linux.ioctl` makes it again on EINTR.

**Numbers and layouts.** Every request number is a constant of the module
that uses it, asm-generic's `_IOC(dir, type, nr, size)` (`linux.ioc`, the
same on AArch64 and x86-64); every struct the kernel takes is a `c` struct
(the lp64 ABI's layout: `gpio.LineRequest`, `i2c.Msg`, `i2c.SmbusData`,
`spi.Transfer`, `tty.Termios`, …). They are checked, not trusted:
`test/hal_linux/uapi.c` prints the requests, sizes, offsets and flags from
the kernel's uapi headers (`linux/gpio.h`, `linux/i2c.h`,
`linux/i2c-dev.h`, `linux/spi/spidev.h`, `asm/termbits.h`,
`asm/ioctls.h`) into `uapi.txt`; `layout.gyr` prints the same names from the
HAL's constants and from its structs as the compiler lays them out
(`addr_of` differences); `run.sh` compares the two on every run.
`uapi.sh` makes `uapi.txt` again where a Linux C compiler is (LINUX_CC, or
zig's `aarch64-linux-musl`, whose kernel headers are the uapi ones).

### 2.1 What is submitted and what is not

| operation | with an executor and io_uring | with epoll | without an executor |
|---|---|---|---|
| a line's next event (`gpio.edge`) | one IORING_OP_READ of a `struct gpio_v2_line_event` | readiness (`os.wake.ready`), then read | the same, waited on the spot |
| a tty's bytes (`tty.read_some`, `write_all`) | one IORING_OP_READ / IORING_OP_WRITE | readiness, then the call | on the spot |
| GET_VALUES, SET_VALUES, GET_LINE, TCGETS, TCSETS, I2C_FUNCS, I2C_SLAVE, SPI_IOC_WR_* | on the spot (they do not wait) | on the spot | on the spot |
| I2C_RDWR, I2C_SMBUS, SPI_IOC_MESSAGE (they wait for the bus) | a thread of its own (§2.2) | a thread of its own | on the spot |

No character device of these implements io_uring's `URING_CMD`, so an ioctl
cannot be submitted: one that waits goes to a thread.

### 2.2 The trait `Ioctl`: on the spot or on a thread

A bus's transactions are written once, generic over
`trait Ioctl { async fn call(&mut self, fd, req, arg) -> Result<i32, Errno> }`,
and a bus value carries its implementation (`i2c.Bus<D: Ioctl>`,
`spi.Dev<D: Ioctl>`):

- **`offload.Offload`** (`open`'s): with an executor, the ioctl runs on a
  thread of its own through `thread.blocking` (docs/threads.md §5.2), the
  task parked and the executor running its other tasks; without one, on the
  spot. `offload.count()` says how many ran on threads.
- **`linux.Spot`** (`open_blocking`'s): always on the spot, so the
  transaction never suspends. A driver that blocks on its bus (`.block()`,
  as the SHT40's `measure` does, docs/drivers.md §3) can only be given such
  a bus in a program that runs an executor: `.block()` of a machine that
  suspends is refused there ("await it instead", docs/async.md §10). The
  executor then waits for the transaction, as a Tier 0 bus makes it wait.

**The offload.** A `#[thread] fn` takes no parameters (docs/threads.md §1):
the job crosses through the typed queue, `thread.qput(Job { fd, req, arg,
out })`, flat numbers. The queue is one for every program, so the thread a
call starts may take another call's job; each result therefore goes back
through its own call's pipe (`out`, eight bytes: the ioctl's value or
−errno), never through the thread's `i64`. The thread is started before its
job is queued (it waits in `qget`), so a start the OS refuses (no slot,
`[threads] max`) queues nothing. The call awaits `blocking.finish` (the
slot freed), then its pipe (`os.wake.ready`). The pipe is an affine `Call`
whose closer reads the result first: a task cancelled while it waits does
not free the memory the thread's ioctl writes before the thread is done.
The ioctl's argument is a local of the awaiting task, used again after the
await so that async lowering keeps it in the task's state.

## 3. GPIO: `hal.linux.gpio`

`output(chip, line, high)`, `output_open_drain`, `input(chip, line, pull)`
request one line with GPIO_V2_GET_LINE_IOCTL (`struct gpio_v2_line_request`,
consumer "gyr"; an output's first value as an OUTPUT_VALUES attribute; an
input with both edges detected and its bias: `Pull.Floating`, `Up`,
`Down`) and keep the line's descriptor in an affine `Output` or `Input`.
The names are hal.gpio's: `set_high`, `set_low`, `set`, `toggle` (GET then
SET), `is_high`, `is_low`, `release`, `close`, so `hal.traits.OutputPin`
(`set_high`, `set_low`) and `InputPin` (`is_high`), new with this task, are
met by hal.gpio's types on a part and by these on a host. Their errors are
dropped (`false` for a read), as a register store has none; `write`,
`level`, `read` give them. `lines(chip, name)` is GPIO_GET_CHIPINFO_IOCTL.

`edge(i, e)` waits for the next edge of kind `e` (`Edge.Change`, `Rising`,
`Falling`) from now on: the events queued before are drained first (the
descriptor read with O_NONBLOCK until EAGAIN, then its flags as they were,
because io_uring honours O_NONBLOCK and a submitted read must wait), as a
part's edge counts no change before the wait. It gives an `EdgeEvent`
(which way, the kernel's CLOCK_MONOTONIC timestamp, the line's sequence
number).

## 4. I2C: `hal.linux.i2c`

`open(path)` (an `Offload` bus) and `open_blocking(path)` (a `Spot` bus)
open `/dev/i2c-N` and read I2C_FUNCS. `write`, `read` and `write_read`
are `hal.traits.I2cBus`; every failure is `I2cError.Nack`, the trait's one
error. An adapter that speaks plain I2C (`FUNC_I2C`: every SoC controller,
a Raspberry Pi's included) takes each transaction as one I2C_RDWR, its
`struct i2c_msg` list the transaction's messages (write_read's two with a
repeated start).

### 4.1 i2c-stub, and the deviation from the plan

i2c-stub implements SMBus transfers only: I2C_RDWR on it is EOPNOTSUPP
(measured on the VM's Fedora 7.2 kernel: I2C_FUNCS 0x0c7f0000, no
`FUNC_I2C`), and no stock module in that kernel offers a simulated adapter
with plain I2C (i2c-gpio needs a platform device userspace cannot make;
i2c-virtio a virtio device the VM does not have; the slave backends an
adapter with slave mode). So the HAL also speaks SMBus, and the SHT40's
transaction sequence reaches the stub through it:

### 4.2 A transaction on an SMBus-only adapter

| transaction | SMBus transfer (I2C_SMBUS) | on the wire |
|---|---|---|
| write of 0 bytes | quick write | the same |
| write of 1 byte | send byte | the same |
| write of 2 bytes | write byte data | the same |
| write of 3 bytes | write word data (data[1] the low byte) | the same |
| write of 4–33 bytes | I2C block write | the same |
| read of 1 byte | receive byte | the same |
| read of n > 1 bytes | n receive bytes | a stop and a start between the bytes |
| write_read of 1 and 1, 2, or ≤ 32 bytes | read byte data, read word data, I2C block read | the same |
| anything else | refused (`Nack`) | — |

I2C_SLAVE names the address first when it changed. The plain read of more
than one byte has no SMBus transfer; as receive bytes it gives the same
bytes from a device that streams them, as i2c-stub does from its register
pointer (send byte sets it, each receive byte reads the register at it and
moves it on, a `u8` that wraps). So the SHT40 driver's sequence, the
command 0xFD then six bytes, reads registers 0xFD, 0xFE, 0xFF, 0x00, 0x01,
0x02 of the stub, which `test/hal_linux/stub.gyr` writes beforehand (write
byte data). The sequence is the driver's own, unchanged; on the wire it
differs from the sensor's only in the read's stops, and an adapter with
plain I2C (a Pi's) takes it as I2C_RDWR. The SHT40's "not acknowledged
while it measures" cannot be shown on the stub, which always acknowledges.

## 5. SPI: `hal.linux.spi`, and ttys: `hal.linux.tty`

`spi.open(path, mode, speed_hz)` (and `open_blocking`) sets the mode, eight
bits a word and the clock (SPI_IOC_WR_MODE, _BITS_PER_WORD,
_MAX_SPEED_HZ); `transfer(tx, rx)`, the new `hal.traits.SpiBus`, is one
SPI_IOC_MESSAGE(1) with a `struct spi_ioc_transfer`, full duplex,
max(tx, rx) bytes (an empty tx clocks zeros; a shorter non-empty one is
refused: `SpiError.Bus`); `write` and `read` are its halves. No kernel
module simulates an spidev, so SPI is tested by its layout (§2) and by
`open`'s error in the container, not against a device.

`tty.open(path, baud)` opens a tty with O_NOCTTY and puts it in raw mode,
8N1, at a baud rate of the CBAUD table (9600 to 921600; another is EINVAL):
TCGETS, cfmakeraw's flags, VMIN 1, VTIME 0, TCSETS. `write_all` and
`read_some` are §2.1's; `write(b)` and `read()` are `hal.traits.UartTx` and
`UartRx` (an error dropped, a read giving 0 when the port fails or its other
end is gone). `pty()` and `pty_name` open `/dev/ptmx`'s master, unlocked
(TIOCSPTLCK), and give its slave's path (TIOCGPTN), for tests.

## 6. Tests (`test/hal_linux/`, `run.sh`)

- **Goldens** (`gyr check --host linux-aarch64`): every program below, and
  `err_caps.gyr` (§1).
- **In a container** (or natively on Linux AArch64): `layout.gyr` against
  `uapi.txt` (§2); `uart.gyr`, a pty pair, bytes through `UartTx` read on the
  master and the master's (a CR among them) through `UartRx`, then the
  spidev's open, built for io_uring, for epoll and with `--check-roots`,
  against `uart.linux-aarch64.expected`.
- **On a Linux machine that loads modules**, as root (`vm.sh`): gpio-sim, a
  chip of eight lines made in configfs; `gpio.gyr` (io_uring) and the same
  built for epoll drive line 0 low, high (through `OutputPin`) and toggled,
  the script reading `sim_gpioN/value` after each, and await edges on line 1
  that the script makes by writing `pull-up` and `pull-down` into
  `sim_gpio1/pull`, the program reading the level back (through
  `InputPin`). i2c-stub with a device at 0x44: three measurements written
  into its registers (23.5 °C and 45 %RH, the same with the temperature's
  CRC wrong, −10.25 °C and 80 %RH: tests/sim.gyr's words) and read by the
  SHT40 driver (`sht40.gyr`, no executor); `sht40_async.gyr` the driver from a
  task on `open_blocking`'s bus, then write_read's three SMBus forms, a word
  written and read back and an address nothing answers, awaited on `open`'s
  bus, six ioctls on threads while a second task ticks; then i2c-stub at
  0x45, nothing at the SHT40's address (`no sensor`). Against
  `kernel.expected`. The machine is `GYR_HAL_VM` (a command prefix that runs
  vm.sh as root and sees the tree and the build directory at the same
  paths), else `sudo -n` on Linux AArch64, else `podman machine ssh sudo`;
  skipped with a line without one or without the modules (vm.sh exits 77),
  a failure under `GYR_HAL_REQUIRED=1` (CI's `hal-linux` job, an arm64
  runner with linux-modules-extra). vm.sh unloads what it loaded and removes
  its configfs chip on every path, and holds `/run/gyr-hal-linux.lock`
  (flock) so that worktrees sharing the VM run one at a time.

## 7. Deferred

- **A Raspberry Pi.** The real-hardware line: an SHT40 on a Raspberry Pi
  5's `/dev/i2c-1`, through I2C_RDWR, read by `test/hal_linux/sht40.gyr`
  built for linux-aarch64, after which `raspberrypi5` joins `tested_on` in
  `std/drivers/sht40/gyr.toml`; and a line of `/dev/gpiochip4` (the
  RP1's) toggled. A one-liner for when a board arrives (bench/sizes.md's
  bridge row says so).
- **CI.** The `hal-linux` job is written (an arm64 runner that loads
  gpio-sim and i2c-stub from linux-modules-extra) but has not run: the tree
  has no CI remote yet. It ran here in the podman machine's VM (Fedora,
  Linux 7.2.7, aarch64).
- **x86-64.** `linux-x86_64`'s syscalls.gyr has the same `sys_ioctl`, but
  hal.linux is neither checked nor run there: std.os's wake source does not
  type-check on that manifest yet (it lacks the epoll wrappers, and the
  x86-64 backend builds no executor: task 69's), and QEMU's emulated
  containers have no gpio-sim.
- **SSD1306.** The plan's other accepted driver does not exist yet.
