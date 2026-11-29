# Accelerated traits

Phase 3, task 65. doc.pdf, "Accelerators & security features": "A
capability that can be done in software has a trait in `std` with a
software implementation, and a part's HAL may implement the same trait on
hardware. The compiler picks the hardware implementation when the
manifest has the engine, exactly as it picks a `program` engine, and the
program never names it."

```
use std.crypto.{sha256, aes128, rng}
use std.math.crc32

let digest = await sha256.hash(&payload)   // RP2350: the SHA-256 block, DMA-fed; ESP32-C3: its SHA accelerator
let tag    = await crc32.of(&frame)        // RP2040, RP2350: the DMA sniffer
let x      = await rng.next()              // RP2350: the TRNG; ESP32-C3: RNG_DATA
await aes128.encrypt_ecb(&key, &mut block) // ESP32-C3: its AES accelerator; software elsewhere
```

This file is the spec of the mechanism (`src/accel.c`, the `hal.accel`
module lookup in `src/module.c`, the redirection in `pass_reach`,
`src/opt.c`, the engine claims in `src/manifest.c`, `gyr size --accel` in
`src/driver.c`, `hw.has` in `src/check.c` and `src/comptime.c`, `accel.X`
in `src/deps.c`), of the four traits' modules (`std/crypto/sha256`,
`std/crypto/aes128`, `std/crypto/rng`, `std/math/crc32`), of std.hw, and
of the engines (`std/hal/accel/`). The simulator models the engines need
are docs/sim_rp2.md §13.4 (the DMA sniffer) and §14 (the RP2350's SHA-256
block and TRNG, `src/sim_accel.c`), and docs/sim_esp.md §13 (the
ESP32-C3's SHA and AES accelerators and RNG, `src/sim_esp_accel.c`).

## 1. The rules

- **One signature on every part.** A trait's resolved functions keep the
  signature of the software ones wherever they resolve to; an engine that
  differs is an error (§8).
- **Every accelerated function is `async`** (the plan: the engines are
  DMA-fed and the core should sleep). doc.pdf's example writes
  `crc32.of(&frame)` and `rng.next()` without `await`; the plan's rule is
  the one followed: `await crc32.of(…)`, `await rng.next()`. The software
  functions complete before their first poll returns (§5).
- **`[accel] NAME = "software"`** in gyr.toml forces the software for a
  part that has the engine: "how constant-time behaviour or a buggy engine
  is handled" (doc.pdf). `"hardware"` insists on the engine and is an
  error on a part without one.
- **A hardware implementation is a struct owning its registers and its DMA
  channel**, so two users of one engine are a compile error the way two
  claims of a pin are (§4).
- **`gyr size --accel`** says which implementation each trait resolved
  to, why, and its bytes (§6).
- **`comptime hw.has(T)`** and **`requires = ["accel.sha256"]`** let a
  driver branch on, or insist on, an engine (§7).

## 2. The mechanism

### 2.1 The trait module

A module of the standard library holds an accelerated trait when it
states its name:

```
pub const ACCEL: Str = "sha256"
pub trait Sha256 { async fn digest(&mut self, data: &[u8]) -> [u8; 32] }
#[accel]
pub async fn hash(data: &[u8]) -> [u8; 32] { digest_of(data) }
```

`ACCEL` is the trait's name in manifests, gyr.toml and `requires` (at
most 16 bytes). The functions marked `#[accel]` are what the compiler
resolves: their bodies are the software implementation. The trait itself
(`Sha256`) is what code generic over the implementation is written
against, with the software's struct (`sha256.Soft`) implementing it
(docs/bytes.md §6.1: a type implements a trait by having its methods).
`hw.has` takes the trait (§7).

### 2.2 The manifest's engines

A part's manifest lists its engines (docs/manifest.md §27):

```
pub const ACCEL: [Accel] = [
    Accel { name: "sha256", engine: "rp2350_sha256" },
    Accel { name: "rng", engine: "rp2350_trng" },
    Accel { name: "crc32", engine: "rp2_sniffer" },
]
```

The engine is the module `hal.accel.ENGINE`, one file,
`std/hal/accel/ENGINE.gyr`, found by `module.c` like any module of the
standard library and loaded only when chosen. Its `#[accel]` functions
have the names and the signatures of the trait module's.

### 2.3 The resolution: `accel_load`

After the program's modules are loaded and before names are resolved (as
`modules_require` and the program engines are), `accel_load` finds each
loaded standard-library module that states `ACCEL`, and for each:

1. reads gyr.toml's `[accel] NAME` (`"software"`, `"hardware"`, or
   absent; anything else is `gyr.toml:N: [accel] sha256 must be
   "software" or "hardware", not "fast"`);
2. finds the manifest's engine for NAME;
3. chooses the engine when there is one and `[accel]` does not say
   `"software"`, and loads `hal.accel.ENGINE`; `"hardware"` without an
   engine is an error (`gyr.toml: [accel] sha256 = "hardware", and the
   rp2040 has no sha256 engine`), as is an engine whose file is missing.

A key of `[accel]` that names no trait the program loads is a warning
(`gyr.toml:11: [accel] sha265 names no accelerated trait the program
uses`): a typo there would leave the engine in use (`test/accel/typo/`).
At most `ACCEL_KEYS` = 16 keys.

The choices are kept in `program.accel` (`ACCEL_MAX` = 8 traits). A
module loaded while engines are loaded may hold a trait in turn: the loop
runs over the modules as they grow. Without a device nothing is chosen.

After the types are checked, `accel_check` compares each `#[accel]`
function of a chosen engine with the trait module's of its name: there
must be one, of the same type (§8).

### 2.4 The calls: `pass_reach`

The walk of `pass_reach` (docs/passes.md §2) makes every call of a trait
module's `#[accel]` function whose trait resolved to an engine a call of
the engine's function of that name, and walks on from there. The
engine's instance is lowered on demand with the software instance's
address spaces (`ir_lower_like`: `hash[flash]`, called with a slice in
flash, becomes the engine's `hash[flash]`). So the software routine is in the image only if something else
calls it (`gyr size --accel` prints a second line for it then), and an
engine nothing calls is not either. `gyr ir -v` prints `reach: accel:
sha256 is hal.accel.rp2350_sha256 (hardware)` per trait.

## 3. The traits and their software

| trait | module | resolved | software | modes |
|---|---|---|---|---|
| `Sha256` | std.crypto.sha256 | `hash(data) -> [u8; 32]` | FIPS 180-4, the compression a `#[checkfree]` kernel | one message of less than 4 GiB at once; `new`/`update`/`finish` for pieces |
| `Aes128` | std.crypto.aes128 | `encrypt_ecb(key, block)`, `decrypt_ecb(key, block)`, `ctr(key, counter, data)` | FIPS 197, table-driven | one block (ECB of one block) both ways; CTR (SP 800-38A §6.5) over whole and partial blocks, the counter a 128-bit big-endian number left at the next block |
| `Crc32` | std.math.crc32 | `of(data) -> u32` | a table of 256 words in flash, built at comptime | CRC-32 as IEEE 802.3 and zip (reflected 0xEDB88320, init and final xor 0xFFFFFFFF); `update` for pieces |
| `Rng` | std.crypto.rng | `next() -> u32` | xoshiro128** | `seed(entropy)` mixes entropy in; `from_seed`, `step` for a generator of one's own |

### 3.1 Sha256

`compress` is `#[checkfree]` (docs/passes.md §6): every index is masked
or a loop bound, every sum wraps, the rotations' amounts are masked, so
`gyr size --checks` finds no check left in the kernel
(`test/accel/checkfree.gyr`: `0 checks remain` on the RP2350). `hash`
calls `digest_of`, a plain function, so that the 104 bytes of state are
its frame on the stack while it runs, not the task's (§5).

### 3.2 Aes128

The S-box and its inverse are 512 bytes of flash; the cipher is not
constant-time (a lookup's address depends on the key and the data), which
is what `[accel] aes128 = "software"` is for on the ESP32-C3, whose engine
is (§4.5). Each resolved call expands the key into an 11-round schedule (176
bytes) in `keyed`, one function the three share so that it stays a call
and its frame is on the stack once (§5). No CBC, GCM or AES-256 yet. The
ESP32-C3 is the one part in the tree with an AES engine (§4.5).

### 3.3 Crc32

doc.pdf's "flash tables, Tier 0": the table is built by the comptime
interpreter (`build_table`) into flash, 1 KB; no CRC-32 table existed in
the tree (std.crc16 is the CRC-16 one, std.bytes' framing CRC-8).

### 3.4 Rng

doc.pdf's software Rng is a "PRNG seeded from ADC noise, Tier 0". No part
in the tree has an ADC HAL, so the seeding hook is honest about it:
`seed(entropy: u32)` mixes what the program has into the generator
(`from_seed(entropy ^ next)`), and until a program calls it the generator
starts every reset from `from_seed(0)` and gives the same sequence, which
the tests lock. xoshiro128** (Blackman and Vigna) has good statistics and
is not a cryptographic generator: its output gives its state away. A
program that needs unpredictable numbers states `requires =
["accel.rng"]` (§7), or seeds from a source it trusts; an ADC HAL's
noise read is what calls `seed` when one exists.

## 4. The engines

An engine's module owns the block: its `reg` declarations are the
module's own (not the manifest's register table), and its claim function
claims the engine's `hal.device.Engine` constant and the DMA channel and
buffers it uses, so a program that claims any of them too is refused at
its own claim:

```
error: DMA11 is claimed by hal.accel.rp2_sniffer, the engine an accelerated
trait the program uses resolved to (gyr size --accel; docs/accel.md §4)
```

(docs/manifest.md §7; `test/accel/err_engine.gyr`, `err_channel.gyr`). Its
resolved function claims the engine at each call (`var e = claim(SHA256);
…; e.leak()`), one claim site in the program. An engine module that
nothing calls (no reference to an `#[accel]` function of its trait
outside it, `accel_called`) claims nothing: a program that uses
`crc32.update` and DMA11 is accepted (`ok_uncalled.gyr`).

**One message at a time.** An engine serves one call at a time; two tasks
that may call it at once would both wait for its interrupt, which the
two-waiters check (docs/exec.md §14.6) refuses as for any event:
`test/accel/err_two_users.gyr` is refused on the RP2350 and the same
program is accepted on the RP2040, where the software never waits. The
ESP32-C3's engines (§4.4-§4.6) never wait either: they poll, and a call
runs to its end before another task can start one, so two tasks may use
them.

### 4.1 hal.accel.rp2350_sha256

The RP2350's SHA-256 block (datasheet §12.13; registers from the
pico-sdk's `hardware/regs/sha256.h`, at 0x400F8000; RESETS bit 17; DREQ
54). `hash` starts the block (`START`, `BSWAP`, `DMA_SIZE` 0: bytes),
has DMA15, paced by the DREQ, feed the message's whole blocks where they
lie (`tr.bytes_addr`), then builds the tail (the rest, 0x80, zeros, the
length in bits) in its own 128-byte buffer and feeds that, one block or
two; the task sleeps on DMA15's interrupt meanwhile (`hal.dma.irq`'s
`DONE[15]`). Then it waits for `SUM_VLD` (the last block's 57 cycles) and
reads `SUM0..7`. A transfer a cancelled call left behind is aborted first.

### 4.2 hal.accel.rp2350_trng

The RP2350's TRNG (datasheet §12.12; at 0x400F0000; RESETS bit 25). The
register offsets and bits are the pico-sdk's `hardware/regs/trng.h`
(docs/sim_rp2.md §14.2). **The boot ROM uses the TRNG first**: for its
per-boot random it cycles the TRNG (and the SHA-256 block) out of reset,
streams raw ring-oscillator samples into the SHA-256 with every check
bypassed and `SAMPLE_CNT1` 0, and then stops the source
(`RND_SOURCE_ENABLE` 0), leaving the block out of reset with its last
sample in `EHR_DATA` (pico-bootrom-rp2350 `src/main/arm/varm_boot_path.c`;
datasheet §12.12.4.1). A TRNG out of reset is therefore not one ready for
use: an engine that configured it only when RESETS held it read that one
sample and then waited for ever on the stopped source — the board's
`accel` hang (docs/hw.md §15.2, `accel_trng`, `bootrom`).

So the first claim of a boot (a static `STARTED`, zero at every start)
**starts it from reset**: RESETS asserts and releases bit 25 and waits for
`RESET_DONE`; `TRNG_DEBUG_CONTROL` 0 (the three checks on: the von Neumann
decorrelator, the CRNGT and the autocorrelation test, their reset state,
datasheet §12.12.2), `TRNG_CONFIG` 0 (chain length 0) and `SAMPLE_CNT1`
200 (`SAMPLES`, a static), every `RNG_ISR` bit cleared, then
`RND_SOURCE_ENABLE` 1. The datasheet's "sample count settings of 20-25"
(§12.12.2) were not enough on a Pico 2 (2026-11-29, measured through the
self-test's return time): at 25 the autocorrelation test failed on the
first sample of every boot, at 50 the autocorrelation test and the von
Neumann decorrelator within 256 samples, at 100 one of two runs of 1024
samples saw an error, at 200 none did (and `accel`, `accel_trng` hung,
where on 2026-11-20 the same image had passed: the margin at 25 was never
there). So the engine starts at 200, eight times the datasheet's, about
16 ms a 192-bit sample. The engine keeps a sample's six words and hands
them out one a call, the sixth first; it waits for a sample by polling
`RNG_ISR`, so `next` never sleeps (an interrupt-driven wait, TRNG_IRQ 39,
is left for later): `EHR_VALID` (bit 0) ends the wait, the six words are
read (`EHR_DATA5` last, which starts the next sample, §12.12.3) and
`EHR_VALID` is cleared through `RNG_ICR`; any error bit (bits 3..1:
`VN_ERR`, `CRNGT_ERR`, `AUTOCORR_ERR`) doubles `SAMPLES` (up to 51 200,
256 times the start; it stays doubled until the next boot) and starts the
TRNG again from reset with it, since a run whose check fails presents no
sample (§12.12.3) and an autocorrelation failure stops the TRNG "until
next reset" (trng.h, `RNG_ISR_AUTOCORR_ERR`): a restart with the same
count could fail the same way for ever, which is what the board's hang
was. The checks stay on at every count. A failed check's run "can occasionally take much
longer to complete: in excess of 100 times the average" (§12.12.4).

### 4.3 hal.accel.rp2_sniffer

The DMA's sniffer on both RP2 parts (RP2040 datasheet §2.5.5.2, RP2350
§12.6.8; `SNIFF_CTRL`/`SNIFF_DATA` from the pico-sdk's `dma.h`). `of`
claims DMA11 (the last channel both parts have) and a one-word sink, sets
`SNIFF_DATA` = 0xFFFFFFFF and `SNIFF_CTRL` = EN, channel 11, `CALC` 1
(CRC-32 over bit-reversed data), `OUT_REV`, `OUT_INV`, and has DMA11 read
the message a byte a transfer, unpaced, into the sink with `SNIFF_EN`
(the manifest's `DMA_SNIFF_EN`); the task sleeps on DMA11's interrupt and
then reads `SNIFF_DATA`, which is the CRC. The empty message is 0 without
a transfer.

### 4.4 hal.accel.esp32c3_sha

The ESP32-C3's SHA accelerator (TRM v1.1, "SHA Accelerator"; registers
from regs.gyr, Espressif's SVD, at 0x6003B000; the model is docs/sim_esp.md
§13.1) in its **typical mode**: `claim` clocks the block and clears its
reset with the digital signature's and the HMAC's, which hold it too
(ESP-IDF's periph_ctrl). `digest_of` sets SHA_MODE 2, then for each block
copies 64 bytes of the message into a buffer on the stack, waits for
SHA_BUSY to clear, writes M_MEM0..15 and writes START (the message's
first block) or CONTINUE; the last bytes are padded in the same buffer
(one block, or two when fewer than nine bytes of the last are free).
H_MEM0..7, read when SHA_BUSY clears, are the digest. M_MEM's and
H_MEM's words hold their bytes in memory order, the first lowest
(ESP-IDF's sha_ll.h copies them as words): that byte order, START's bit
and the reset bits are the TRM's and ESP-IDF's as this task read them,
and what the board run (§9) confirms.

regs.gyr had START's and CONTINUE's one field at bits 1..31 with bit 0
reserved, as the SVD (version 18) says; the TRM puts the bit that starts
the block at 0 and ESP-IDF writes 1. Those two registers are corrected by
hand in regs.gyr, with a comment (its header names the exception).

Only the copy into the buffer reads the message, so the instance for a
message in flash (`hash[flash]`) differs from the RAM one by that loop
(`fill`), and the rest (`feed`, `block`, `le`) is one function each. The
instance a flash message makes is still above the default
`mono_budget` of 256 bytes once its one-call helpers are copied in, as
the software's is on every part (a warning only).

**Why not DMA.** The plan's engines are DMA-fed so that the core sleeps;
the C3's DMA-SHA mode takes the message from a GDMA channel and raises
the SHA interrupt at the end. Its interrupts and executors are task 56b's
and were not in the tree when this was written, and a 64-byte block is
16 stores and a short wait, little more than setting up a GDMA
descriptor would be. So `hash` is fed by the core and never suspends: on the C3
`sha256.hash(&m).block()` is a call (docs/async.md §10), and no GDMA
channel is claimed. A DMA mode for long messages, with the SHA source
waking the task, is what waits on 56b.

### 4.5 hal.accel.esp32c3_aes

The C3's AES accelerator (TRM v1.1, "AES Accelerator"; at 0x6003A000;
docs/sim_esp.md §13.2) in its typical mode: `claim` clocks it, clears its
reset with the digital signature's, and leaves DMA_ENABLE 0. Each call
waits for AES_STATE 0, writes AES_MODE (0: AES-128 encryption, 4: its
decryption) and KEY_0..3, then per block TEXT_IN_0..3, TRIGGER, waits for
AES_STATE 0 and reads TEXT_OUT_0..3; each word holds four bytes in memory
order, the first lowest (ESP-IDF's aes_ll.h), AES_ENDIAN at its reset
value. `encrypt_ecb` and `decrypt_ecb` are one block; `ctr` runs CTR on
the block's encryption a counter block at a time, counting the counter
up as the software's `ctr_xor` does (SP 800-38A §6.5), so a message in
pieces of whole blocks goes on where the last left the counter. The
three share `keyed`, the one site that claims AES_ENGINE (§4). Like the
SHA engine it polls and never suspends; the block's DMA modes (its own
CTR, CBC, GCM) need the GDMA and 56b's interrupts. The key is in the
block's registers until the next call writes another: a program that
must not leave it there says `[accel] aes128 = "software"` or overwrites
it.

### 4.6 hal.accel.esp32c3_rng

The C3's random number generator (TRM v1.1, "Random Number Generator"):
RNG_DATA, APB_CTRL_RND_DATA in regs.gyr at 0x600260B0, a word that mixes
noise from the RF subsystem or the SAR ADC; docs/sim_esp.md §13.3 is the
model. It needs no clock, reset or start: `claim` claims RNG_ENGINE and
nothing else, and `next` xors 16 loads of RNG_DATA, as ESP-IDF's
`esp_random` xors every load of the 16 APB cycles it waits between two
words, so a number holds at least one new word; it never waits for a
sample and never suspends.

**What is random.** The TRM: the words are random while the radio
(Wi-Fi or BLE) or the SAR ADC's entropy source is on; with both off they
are pseudo-random. ESP-IDF's `bootloader_random_enable` turns the SAR
source on through the analog block's internal I2C registers, a sequence
this task does not have from a document it could check, and the radio is
on only while a program runs it (task 60's blob). So on the C3
`rng.next()` is the hardware's word, true random once a radio runs and
otherwise as good as the TRM's pseudo-random mode, which `gyr size
--accel` does not tell apart: a program that needs unpredictable numbers
before its radio is on seeds from a source it trusts. Turning the SAR
source on is open.

## 5. What `async` costs the software

The software completes before its first poll returns, so its cost is the
async lowering's: the state a task holds across the call and the code of
the call's state machine. Measured by `gyr size` on one call in `async fn
main`, the resolved call against the same work by name (rp2040 and
attiny85 alike):

| trait | flash | task state |
|---|---|---|
| Sha256 (`hash` against `new`/`update`/`finish`) | +176 B (RP2040, ATtiny85) | the 32-byte result and the borrowed slice |
| Crc32 (`of` against `update`, ATtiny85) | 0 B (the call folds away) | 0 |
| Rng (`next` against `step` of a generator of one's own) | smaller (`from_seed` not needed) | 0 |

What made a software routine expensive in a task was not the poll but
where its locals went: stage `flatten` copied small callees into the
async function, so a key schedule's 176 bytes became the task's state, one
copy per call (1137 bytes for one each of AES's three calls). Since this
task a callee whose slots hold more than `OPT_FLAT_FRAME` (64) bytes stays
a call from an async function (docs/passes.md §9.1), and the trait modules
keep their large state in plain functions (`sha256.digest_of`,
`aes128.keyed`): the same three AES calls hold 81 bytes.

## 6. `gyr size --accel`

The image is built (as plain `gyr size` does) and a line printed per
accelerated trait the program loads, in load order:

```
accel     rp2350
aes128    software  std.crypto.aes128  1262 bytes of flash, 0 of RAM  (the rp2350 has no aes128 engine)
rng       hardware  hal.accel.rp2350_trng  144 bytes of flash, 25 of RAM  (the rp2350's manifest lists the engine rp2350_trng)
sha256    hardware  hal.accel.rp2350_sha256  1450 bytes of flash, 128 of RAM  (the rp2350's manifest lists the engine rp2350_sha256)
crc32     hardware  hal.accel.rp2_sniffer  108 bytes of flash, 4 of RAM  (the rp2350's manifest lists the engine rp2_sniffer)
```

The bytes are the chosen module's: its functions' flash in the image
(`avr_bytes_of_files`, `thumb_bytes_of_files`, as `gyr size --driver`
counts) and its statics in RAM; the HAL modules an engine uses (hal.dma)
are not counted. The reason is the manifest's engine, `[accel] NAME =
"software" in gyr.toml; the rp2350 has the engine …`, or `the rp2040 has
no sha256 engine`. A trait whose module is loaded and none of whose
functions is in the image says `not called`; where the trait resolved to
an engine and the program still calls software of its module, a second
line gives those bytes. A program that loads none: `the program uses no
accelerated trait`. Goldens: `test/accel/all_rp2350.gyr`,
`all_rp2040.gyr`, `all_atmega328p.gyr`, `all_esp32c3.gyr` (the plan's three
targets: the RP2350, the RP2040 and the ESP32-C3), `soft/sha256.gyr`,
`esp32c3/soft/soft.gyr`.

## 7. `hw.has` and `requires`

`std.hw`'s `has(T)` (docs/comptime.md §7) is `#[comptime]`: `const FAST:
bool = comptime hw.has(Sha256)`. It is true when the part's manifest
lists an engine for T's `ACCEL`, whatever gyr.toml's `[accel]` says (it
asks what the part has; `gyr size --accel` says what is used). T is a
trait of a standard-library module that states `ACCEL`, named through
its module (`aes128.Aes128`) or imported. Errors: `hw.has takes a trait,
as in hw.has(Sha256)` (a struct, a value), `hw.has takes an accelerated
trait, as in hw.has(Sha256): a trait of a module of the standard library
that states its ACCEL` (`hal.traits.UartTx`), and outside a comptime
evaluation `'has' is #[comptime]: it runs only at compile time, …`.
Goldens: `test/accel/has_rp2350.gyr`, `has_rp2040.gyr`, `has_esp32c3.gyr`, `has_attiny85.gyr`,
`err_has.gyr`, `err_has_type.gyr`, `err_has_runtime.gyr`.

`requires = ["accel.sha256"]` in a package's gyr.toml (docs/deps.md §7)
is met when the part's capability set has `accel.sha256`: each engine of
`ACCEL` adds `accel.NAME` to it (docs/manifest.md §17). A project that
forces the software (`[accel] sha256 = "software"`) has `accel.sha256 =
software` instead, which does not meet it: the package said a software
fallback is not acceptable. Goldens: `test/accel/requires_rp2350.gyr`
(accepted), `err_requires.gyr` (the RP2040), `strict_soft/` (the RP2350
with the software forced), with the package `test/accel/strict/`.

## 8. Errors

| where | message |
|---|---|
| gyr.toml | `[accel] NAME must be "software" or "hardware", not X`; `[accel] NAME = "hardware", and the PART has no NAME engine (its manifest's ACCEL, docs/accel.md §2)`; `[accel] has more than 16 keys (ACCEL_KEYS)`; the warning `[accel] NAME names no accelerated trait the program uses` |
| the manifest | `the PART's manifest lists the engine 'E' for NAME, and hal/accel/E.gyr is not a file of the standard library`; docs/manifest.md §27's errors at `ACCEL` |
| an engine | `'f' is #[accel], and M, the module of NAME, has no #[accel] fn of that name for it to stand in for`; `the engine's 'f' is T1, and M's is T2: an engine keeps the signature of the function it stands in for` (a note at the software's); `M, the PART's engine for NAME, has no #[accel] fn` |
| claims | §4 |
| the program | `the program uses more than 8 accelerated traits (ACCEL_MAX)` |
| `hw.has` | §7 |

## 9. Tests, numbers and open evidence

- `test/accel/sha256.gyr`: FIPS 180-4's four examples through
  `sha256.hash` against the standard's digests, then the engine against
  the software on every length 0..300; `sha256.run.sim` on the RP2350
  (the SHA-256 block: `PPPP` and 0 lengths differing, 903 blocks: 6 for
  the vectors and Σ over n ≤ 300 of ⌊n/64⌋ + (2 if n mod 64 ≥ 56 else 1)
  = 897), `rp2040.run.sim` (software, the same output), `soft/` (the
  RP2350 with `[accel] sha256 = "software"`: the same digests, neither
  the block nor a DMA channel touched);
- `std/crypto/aes128/tests`: FIPS 197 Appendix A.1 (the key expansion),
  B and C.1, SP 800-38A F.5.1/F.5.2 (CTR-AES128), whole and in pieces;
- `std/math/crc32/tests`: 0xCBF43926 by `of`, in pieces and through the
  trait, the empty message 0, table entries 1 and 128 as zlib's; under
  `--target rp2040`/`rp2350` `of` is the sniffer; `test/accel/crc32.run.sim`
  and `rp2040_crc32.run.sim`: the check value through the sniffer, nine
  transfers on DMA11; `test/dma/model/sniff.gyr`: the sniffer's modes
  against the CRC catalogue (docs/sim_rp2.md §13.4);
- `std/crypto/rng/tests`: xoshiro128** from (1, 2, 3, 4) (0x2D00 and 0,
  worked by hand), `from_seed(0)`'s state, the program generator's
  sequence unseeded and after `seed(0x12345678)` (values from the
  published algorithm by a separate script; the tests' gyr.toml keeps
  the software on the RP2350); `test/accel/rng.run.sim`: the TRNG path,
  seeded by the script, its bytes worked out from the model's documented
  sequence; `rp2040_rng.run.sim`: the software's;
- `test/accel/regs.gyr`: both RP2350 models at their registers, the TRNG
  first as the boot ROM leaves it (`trng_boot`, docs/sim_rp2.md §14.2);
- the ESP32-C3 (`test/accel/esp32c3/`, its gyr.toml the part's):
  `sha256.gyr` with `sha256.run.sim`, ../sha256.gyr's checks on the SHA
  accelerator (FIPS 180-4's four examples, the engine against the
  software on every length 0..300, 903 blocks); `aes128.gyr` with
  `aes128.run.sim`, FIPS 197 B and C.1 both ways, SP 800-38A F.5.1 and
  F.5.2 in two pieces, the engine against the software on 64 keys both
  ways and CTR on every length 0..100 (438 blocks encrypted, 66
  decrypted, worked out in the script); `rng.gyr` with `rng.run.sim`, the
  RNG from `trng 1`, each number the xor of 16 words of the model's
  sequence, worked out by a separate script; `soft/` (all three forced
  to software: the same vectors, the software generator's numbers, no
  engine touched); `err_engine.gyr` (the program claims AES_ENGINE too);
  `regs.gyr`, `err_sha.gyr`, `err_aes.gyr` (the models at their registers
  and their refusals, docs/sim_esp.md §13); and `gyr test std/crypto
  std/math/crc32 --target esp32c3` in test/run.sh, the trait modules'
  own tests (FIPS 197, SP 800-38A, FIPS 180-4) on the engines;
- `test/hw/esp32c3/accel/` and `test/hw/esp32c3/accel.sh`: the C3's
  board self-test, the engines against the vectors and the software and
  the RNG's words, its verdict on UART0's deferred log and the LED;
  `accel.run.sim` and `accel.sh --dry-run` (in test/esp.sh) run it on the
  simulator. **Open: the run on an ESP32-C3 SuperMini** (no board here;
  and flashing a Gyr program as an application image is task 56's image
  step, not merged when this was written): it is what checks the
  engines' byte order, START's bit, the reset bits and RNG_DATA on
  silicon;
- `test/hw/selftest/accel/`: the board self-test (docs/hw.md §15),
  run in the simulator on both parts by `test/hw/selftest/run.sh`, with
  its parts `accel_sha`, `accel_crc`, `accel_trng` and the boot ROM's
  leftovers `bootrom` (docs/hw.md §15.2). On a Pico 2 (2026-11-18, the
  engine before §4.2's start from reset) `accel` did not come back: the
  TRNG's stopped source; the run of this engine on a Pico 2 and a Pico
  is **open**: it is what checks the SHA-256 block's byte order, the
  TRNG's start-up, and the sniffer's CRC mode on silicon.

The software implementations' bytes (`gyr size --accel`, one program
using all of a trait's resolved functions; RAM: the module's statics;
stack: `gyr stack`'s worst case of that program):

| trait | RP2350 (software forced) | smallest part it builds for |
|---|---|---|
| Sha256 | 1514 B flash, 0 B RAM, 344 B stack | ATtiny85: 3650 B flash, 0 B RAM, 292 B stack |
| Aes128 (ECB both ways and CTR) | 2050 B flash, 0 B RAM, 332 B stack | ATtiny85: 2916 B flash, 0 B RAM, 241 B stack |
| Crc32 | 1066 B flash (1024 the table) | ATtiny85: 1126 B flash |
| Rng | 146 B flash, 16 B RAM | ATtiny85: 516 B flash, 16 B RAM |

## 10. The ESP32-C3

Done as a follow-up of task 65 (§4.4-§4.6, docs/sim_esp.md §13, §9's
tests). What the list below asked and what was done differ in one way:
the SHA and AES engines are fed by the core and poll, they do not own a
GDMA channel (§4.4, "Why not DMA"), so the manifest has no GDMA facts for
them and the simulator no GDMA model. Their DMA modes, and an RNG whose
SAR entropy source Gyr turns on, are open. The ESP32-C6 shares the SHA
and AES register layout but clocks and resets its blocks through its PCR
(not SYSTEM's PERIP_CLK_EN1 and PERIP_RST_EN1) and has its RNG elsewhere,
so its manifest lists no engine yet: its engines would be the C3's with
another `claim`, tested on a C6 machine with the two blocks.

What the follow-up was asked for:

- `std/hal/accel/esp32c3_sha.gyr`: `#[accel] pub async fn hash(data:
  &[u8]) -> [u8; 32]`, a struct owning the SHA block and its GDMA
  channel, a `#[claim]` of its `Engine` constant;
- `std/hal/accel/esp32c3_aes.gyr`: `encrypt_ecb`, `decrypt_ecb`, `ctr`
  with std.crypto.aes128's signatures (§3.2), the AES block and its GDMA
  channel;
- `std/hal/accel/esp32c3_rng.gyr`: `next() -> u32` from `RNG_DATA_REG`
  (its entropy conditions: the RF subsystem or the SAR ADC on);
- the C3's manifest: `ACCEL: [Accel] = [Accel { name: "sha256", engine:
  "esp32c3_sha" }, Accel { name: "aes128", engine: "esp32c3_aes" },
  Accel { name: "rng", engine: "esp32c3_rng" }]`, an `Engine` constant
  per engine, and the GDMA facts the engines claim (no CRC engine: the C3
  keeps the table);
- simulator models of the SHA, AES and RNG blocks for its RV32 machine
  (behavioural, as §14 of docs/sim_rp2.md: the SHA block may reuse
  `sha256_compress`), and GDMA if the engines are DMA-fed;
- `test/accel/all_esp32c3.gyr` (the plan's third `--accel` target), the
  engine-against-software runs of §9 on the C3, and a board self-test.

Nothing in `src/` changes for it: the mechanism finds engines by the
manifest.

## 11. Limits

| limit | value | where |
|---|---|---|
| `ACCEL_MAX` | 8 | accelerated traits in one program (`src/resolve.h`) |
| `ACCEL_NAME` | 48 | a trait's or an engine's name, read from the trees |
| `ACCEL_KEYS` | 16 | keys of gyr.toml's `[accel]` |
| `MF_MAX_ACCEL` | 8 | engines in a manifest's `ACCEL` (`src/manifest.h`) |
| `OPT_FLAT_FRAME` | 64 | docs/passes.md §9.1 |
