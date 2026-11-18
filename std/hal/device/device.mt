// The facts a device manifest states, as types. A manifest is the module
// hal.devices.NAME: it declares DEVICE, VECTORS and INTERRUPTS with the
// types below, one Pin constant per pin, and its registers with `reg`.
// The compiler reads the values after comptime has evaluated them, so a
// new part is a new manifest and nothing in the compiler changes. The
// rules are in docs/manifest.md.

// The core's instruction set, as the AVR families name it: Avr25 has no
// MUL and no JMP/CALL (8 KB of flash or less), Avr5 has both. ArmV6m is
// the Cortex-M0+'s ARMv6-M (Thumb-1 with BL, the barriers, MRS and MSR);
// ArmV8mMain the Cortex-M33's ARMv8-M Mainline (Thumb-2, hardware divide,
// the exclusives; its FPU is CAPS.fpu32). Such a part also declares
// CORTEX (docs/manifest.md §16, §20). Rv32 is a 32-bit RISC-V core; such
// a part declares RISCV, which says which RV32 (docs/manifest.md §24).
pub enum Arch { Avr25, Avr5, ArmV6m, ArmV8mMain, Rv32 }

// A memory: where it starts in its own address space, its size in bytes,
// and the size of a programming page (0 when it has none).
pub struct Memory {
    pub start: u32,
    pub size: u32,
    pub page: u16,
}

// The I/O space, in data addresses: I/O address 0 is at base; sbi, cbi,
// sbis and sbic reach [base, bit_end); in and out reach [base, end).
// Registers between end and the start of SRAM take lds and sts. On a part
// whose SRAM is below its I/O space (a Cortex-M), registers lie in [base,
// end), and bit_end = base: no instruction reaches a bit.
pub struct Io {
    pub base: u32,
    pub bit_end: u32,
    pub end: u32,
}

pub struct Device {
    pub name: Str,
    pub arch: Arch,
    pub osc: Frequency,     // the internal oscillator
    pub clock: Frequency,   // the system clock with factory fuses
    pub signature: [u8; 3],
    pub flash: Memory,
    pub sram: Memory,
    pub eeprom: Memory,
    pub io: Io,
    pub reserved: u16,      // bytes at the top of SRAM the runtime keeps (the trap reason)
}

// A pin: its port letter (b'B') and bit. A function claims one by naming
// its Pin parameter in #[claim(...)]; each pin is claimed once per program.
pub struct Pin {
    pub port: u8,
    pub bit: u8,
}

// A DMA channel (docs/dma.md §3): a part with DMA names one constant per
// channel, DMA0 and up; hal.dma's channel() claims one as a function
// claims a pin, once per program. n is its number.
pub struct DmaChannel<n: u8> {}

// An accelerator engine (docs/accel.md §4): a part names one constant per
// engine it has (SHA256, TRNG, SNIFFER), and the engine's module in
// hal.accel claims it as a function claims a pin, once per program. id
// tells the part's engines apart.
pub struct Engine {
    pub id: u8,
}

// An entry of a manifest's ACCEL (docs/accel.md §2): the accelerated trait
// by the name its module states (`ACCEL` of std.crypto.sha256: "sha256"),
// and the engine that implements it, the module hal.accel.ENGINE.
pub struct Accel {
    pub name: Str,
    pub engine: Str,
}

// What a pin interrupt can detect.
pub struct Sense {
    pub low: bool,
    pub change: bool,
    pub falling: bool,
    pub rising: bool,
}

// A pin interrupt: its vector, what it detects, and the pins that raise
// it, in the order of their enable bits (pins[k] is mask bit k).
pub struct ExtInt {
    pub vector: Str,
    pub sense: Sense,
    pub pins: [Pin],
}

// How an input pin is held when nothing drives it. A manifest names the
// ones its part has (the ATtiny85: `pullup`), and `input(pullup)` takes
// one (docs/exec.md §4).
pub enum Pull { Floating, Up, Down }

// What a pin interrupt is asked to detect. A manifest names the senses
// as constants (`change`, `falling`, ...); which interrupt can detect
// which is its INTERRUPTS table, and #[sense] checks a call against it
// (docs/manifest.md §9).
pub enum Edge { Low, Change, Falling, Rising }

// A source that can wake the part: its vector's number in VECTORS. A
// manifest names its wake sources after their vectors (`PCINT0`), for
// power.sleep(mode, wake_on = [...]).
pub struct Wake {
    pub vector: u8,
}

// The field that turns on a vector's interrupt: the vector's name in
// VECTORS, a register of the device and one of its fields. A manifest
// lists, in ENABLES, the enable field of every vector but the reset
// (docs/manifest.md §12); the backend checks that a program sets no
// enable of a vector it does not bind (docs/avr.md §4).
pub struct Enable {
    pub vector: Str,
    pub reg: Str,
    pub field: Str,
}

// A sleep mode, by the name of its variant of the manifest's enum Mode,
// and the sources that wake the part from it (the datasheet's table of
// sleep modes). A manifest lists every mode in its SLEEP, and
// power.sleep's wake_on is checked against it (docs/manifest.md §10).
pub struct Sleep {
    pub mode: Str,
    pub wake_on: [Wake],
}

// The registers the runtime and the simulator find by what they do, by
// name (docs/manifest.md §14). A name "" says the part has none. The
// fields each must have are named in the comments.
pub struct System {
    pub reset_flags: Str,   // why the part reset: porf, wdrf (extrf, borf)
    pub watchdog: Str,      // wdp, wde, wdce, wdie, wdif (wdp3)
    pub sleep: Str,         // se, sm
    pub pull_ups: Str,      // pud: the pull-ups of every port off
    pub int_sense: Str,     // isc0: what INT0 senses (0 low, 1 change, 2 falling, 3 rising)
}

// An 8-bit Timer/Counter with two compare units (the AVR's Timer/Counter0
// block): its registers, and its three vectors by name (their enables and
// flags are the vectors' ENABLES and FLAGS).
pub struct Timer8 {
    pub control_a: Str,     // wgm (bits 0-1), com (bits 4-7)
    pub control_b: Str,     // cs0 (bits 0-2), wgm2 (bit 3), foc (bits 6-7)
    pub count: Str,
    pub compare_a: Str,
    pub compare_b: Str,
    pub prescaler: Str,     // tsm (bit 7) and the prescaler's reset (bit 0)
    pub overflow: Str,      // the vector of the overflow
    pub match_a: Str,       // of compare match A
    pub match_b: Str,       // of compare match B
}

// The 16-bit Timer/Counter with two compare units (the ATmega's
// Timer/Counter1 block): its registers (the 16-bit ones two bytes, the low
// one first, written through the block's TEMP), and its three vectors by
// name. Its prescaler is TIMER0's. The cpu engine's isr mode counts on it
// (docs/program.md §17.11).
pub struct Timer16 {
    pub control_a: Str,     // wgm1 (bits 0-1), com1b, com1a (bits 4-7)
    pub control_b: Str,     // cs1 (bits 0-2), wgm12, wgm13 (bits 3-4)
    pub count: Str,
    pub compare_a: Str,
    pub compare_b: Str,
    pub overflow: Str,
    pub match_a: Str,
    pub match_b: Str,
}

// The ATtiny85's Timer/Counter1 (docs/manifest.md §14, docs/sim.md §8.3.2):
// 8 bits on a prescaler of its own, one control register (cs1: bits 0-3,
// the clock divided by 2^(cs1 - 1); com1a 4-5, pwm1a 6, ctc1 7), and OCR1C,
// its TOP in CTC mode. The cpu engine's isr mode counts on it there.
pub struct Timer8Fast {
    pub control: Str,
    pub count: Str,
    pub compare_a: Str,
    pub compare_b: Str,
    pub top: Str,
    pub overflow: Str,
    pub match_a: Str,
    pub match_b: Str,
}

// A pin change interrupt of INTERRUPTS and the register whose bits enable
// its pins (bit k: pins[k]).
pub struct PinChange {
    pub vector: Str,
    pub mask: Str,
}

// A serial port (the AVR's USART block): its registers and its TX pin.
pub struct Usart {
    pub control_a: Str,     // udre (bit 5), u2x (bit 1), txc (bit 6)
    pub control_b: Str,     // txen (bit 3)
    pub control_c: Str,
    pub baud: Str,          // 12 bits: bit time (16 or, with u2x, 8) x (baud + 1) cycles
    pub data: Str,
    pub tx: Pin,
}

// The AVR's Universal Serial Interface (USI): its registers and its two
// pins in two-wire mode, SDA (DI) and SCL (USCK). The fields each register
// must have are named in the comments; hal.usi drives it as an I2C master
// and the simulator models its two-wire mode (docs/drivers.md §2,
// docs/sim.md §8.7).
pub struct Usi {
    pub data: Str,          // the shift register (8 bits, the MSB drives SDA)
    pub buffer: Str,        // the shift register as it was at the counter's last overflow
    pub status: Str,        // usicnt (bits 0-3), usidc, usipf, usioif, usisif
    pub control: Str,       // usitc, usiclk, usics (2), usiwm (2), usioie, usisie
    pub sda: Pin,
    pub scl: Pin,
}

// ---- the capability set (docs/manifest.md §17) ---------------------------------

// What a library may rely on, per doc.pdf's capability table: a driver's
// mote.toml says `requires = ["ram >= 1.2 KB", "dma"]` or `tier = N` in
// The executor async fn main runs on when mote.toml does not say
// ([std] exec, docs/exec.md §14.1): a manifest may state EXEC: Exec; without
// it the full executor runs where CAPS has datastacks.
pub enum Exec { Micro, Full }

// these terms, and the compiler refuses a part that lacks one, naming it.
// RAM and flash are DEVICE.sram.size and DEVICE.flash.size; the tier is
// computed from the set with the presets of docs/deps.md §7, never stated.
pub struct Caps {
    pub softfloat: bool,        // flash for the soft f32 routines (>= 8 KB)
    pub softfloat64: bool,      // and for soft f64 (>= 32 KB)
    pub fpu32: bool,            // hardware f32
    pub fpu64: bool,            // hardware f64
    pub exact_timing: bool,     // the core runs from SRAM or uncached flash: cycle counts are exact
    pub datastacks: bool,       // RAM to spare for a [memory] data region (>= 1 KB)
    pub dma: bool,
    pub cores: u8,              // cores that run Mote programs (`core N { }` blocks)
    pub programs: Str,          // the engine of the `program` construct: "pio", or "" for none
    pub radio: bool,
    pub usb: bool,
}

// ---- a Cortex-M part (docs/manifest.md §16) ------------------------------------

// The core and what its startup needs. VECTORS holds the exceptions by
// number less one: VECTORS[0] is the reset (exception 1), VECTORS[2] the
// HardFault, VECTORS[14] SysTick, VECTORS[15 + n] external interrupt n;
// "" is a reserved entry, which no #[isr] can name.
pub struct Cortex {
    pub prio_bits: u8,          // implemented priority bits of the NVIC: 2 on ARMv6-M
    pub irqs: u8,               // external interrupts the NVIC has
    pub vectors: u32,           // the vector table when the program starts (VTOR)
    pub stacks: [u32],          // each core's initial MSP, core 0 first
    pub systick_ref: Frequency, // SysTick's reference clock; 0: none
    pub cpuid: u32,             // what CPUID reads
    pub launch: Str,            // how core 0 starts a held core: "sio-fifo" (the RP2 bootrom's handshake)
}

// A line each core of the part takes on its own (docs/manifest.md §23,
// docs/cores.md §2): `vector` core 0's, `core1` core 1's (a TIMER alarm per
// core, the RP2040's two SIO FIFO interrupts). A library's handler of
// `vector` that core 1's program binds goes to `core1`.
pub struct CoreVector {
    pub vector: Str,
    pub core1: Str,
}

// A priority executor's software interrupt (docs/manifest.md §21,
// docs/exec.md §15): the executor of `#[executor(priority = level)]`
// tasks runs in the handler of `vector`, which the program pends to wake
// them, at NVIC priority `priority` (a byte whose low bits the NVIC does not
// implement are 0), below the device interrupts' 0.
pub struct Executor {
    pub level: Str,             // "high" or "mid"
    pub vector: Str,            // PendSV, or an external interrupt nothing else raises
    pub priority: u8,
}

// A region of the memory map: its access ("r", "rw", "rx" or "rwx": w is
// RAM, x lets instructions be fetched) and what an access costs beyond
// the core's own cycles, for the simulator and later for mote timing: a
// single load or store takes `cost` cycles plus `wait`, and with `miss` a
// cache sits in front, whose first access to each `line`-byte line costs
// `miss` more (docs/sim_cm.md §6).
pub struct Region {
    pub name: Str,
    pub start: u32,
    pub size: u32,
    pub access: Str,
    pub cost: u8,
    pub wait: u8,
    pub miss: u16,
    pub line: u16,
}

// A parameter of a peripheral block: its interrupt, its reset bit, ...
pub struct Param {
    pub key: Str,
    pub value: u32,
}

// A peripheral block by what it is: the model the simulator runs for it
// (docs/sim_rp2.md), its name, where it sits and what an access to it
// costs, and its parameters.
pub struct Block {
    pub model: Str,
    pub name: Str,
    pub base: u32,
    pub size: u32,
    pub cost: u8,
    pub wait: u8,
    pub params: [Param],
}

// The atomic register aliases of a range of peripheral space: a store to
// a register's address + xor flips the bits written, + set sets them and
// + clear clears them, each in one bus access (RP2040 datasheet §2.1.2):
// every register in [start, end) has them.
pub struct Atomic {
    pub start: u32,
    pub end: u32,
    pub xor: u32,
    pub set: u32,
    pub clear: u32,
}

// A register whose set, clear and xor are registers of their own (the
// RP2040's SIO: GPIO_OUT_SET, GPIO_OUT_CLR, GPIO_OUT_XOR), by name.
pub struct Alias {
    pub reg: Str,
    pub set: Str,
    pub clear: Str,
    pub xor: Str,
}

// A second-stage loader (docs/manifest.md §16.6): code the boot ROM copies
// out of flash and runs before the program, to set up the flash for
// execute-in-place. Its bytes go at DEVICE.flash.start, before the vector
// table at CORTEX.vectors; the boot ROM copies them to `load` and calls
// them there.
pub struct Boot2 {
    pub name: Str,              // as [target] boot2 names it: "w25q080"
    pub image: [u8],            // the bytes
    pub code: u32,              // the instructions' bytes at its start; the rest is data
    pub load: u32,              // where the boot ROM copies it and runs it
    pub crc: bool,              // its last four bytes are the CRC-32 the boot ROM checks
}

// Flashing by copy (docs/flash.md §9): held in BOOTSEL, the boot ROM shows
// a USB drive, and writes the UF2 blocks of its family copied to it into
// flash.
pub struct Uf2 {
    pub family: u32,            // the part's UF2 family ID
    pub board: Str,             // the Board-ID the drive's INFO_UF2.TXT gives
    pub volume: Str,            // the drive's volume name
}

// Flashing and debugging through a CMSIS-DAP probe over SWD (docs/flash.md
// §10, docs/manifest.md §16.7): the part as the probe reads it, and how
// its boot ROM's flash functions are found and called.
pub struct Swd {
    pub dpidr: u32,             // what the SW-DP's DPIDR reads (bits 15:12: 2 ADIv5, 3 ADIv6)
    pub targetid: u32,          // what its TARGETID reads
    pub targetsel: u32,         // the TARGETSEL that selects core 0's DP on a multidrop bus; 0: not multidrop
    pub ap: u32,                // core 0's MEM-AP: its number (ADIv5) or its base address (ADIv6)
    pub rom_at: u32,            // where the boot ROM holds its magic
    pub rom_magic: [u8],        // the magic
    pub table: u32,             // the address of the halfword that points at its function table
    pub flags: u32,             // 0: (code, address) pairs; else entries carry flags, and these are called
    pub setup: [RomCall],       // called first, each with its argument in r0
    pub functions: [Str],       // connect, exit XIP, erase, program, flush the cache, enter XIP
    pub scratch: u32,           // SRAM the flash algorithm may use (8 KB): trampoline, stack, a sector
    pub sector: u32,            // bytes one erase clears
    pub block: u32,             // the erase function's block size and block command
    pub block_cmd: u32,
    pub rom_cpacr: u32,         // the CPACR bits the boot ROM leaves set when it enters the image, which its functions need: 0 on a core without CPACR
}

// A boot ROM function called with one argument (Swd.setup).
pub struct RomCall {
    pub code: Str,              // its two-letter code: "SR"
    pub arg: u32,
}

// A PLL's settings: out = ref / refdiv * fbdiv / (postdiv1 * postdiv2).
pub struct Pll {
    pub refdiv: u32,
    pub fbdiv: u32,
    pub postdiv1: u32,
    pub postdiv2: u32,
}

// An image's metadata block (docs/manifest.md §20.2): words the boot ROM
// of a part looks for within the first `within` bytes of an image before
// it starts it (the RP2350's IMAGE_DEF, its datasheet §5.9), from its
// start marker to its end marker. The backend puts them right after the
// vector table.
pub struct ImageDef {
    pub words: [u32],
    pub within: u32,
}

// ---- a RISC-V part (docs/manifest.md §24) --------------------------------------

// The core the image starts on, and what its startup needs. VECTORS of
// such a part holds the reset, then the interrupt sources by number:
// VECTORS[1 + n] is source n of its interrupt controller.
pub struct Riscv {
    pub isa: Str,               // "rv32imc": rv32i or rv32e, then the letters m, a, c, then _zba_zbb_zbs_zbkb
    pub atomics: Str,           // "masked": Atomic<T> masks interrupts (no A extension); "native": lr.w/sc.w and the AMOs
    pub irqc: Str,              // the interrupt controller: "c3" (the ESP32-C3's interrupt matrix), "xh3irq", "none"
    pub lines: u8,              // CPU interrupt lines the controller maps sources to (0: sources are lines)
    pub vector_align: u32,      // the alignment mtvec's base needs (256 on the C3, whose table is 4 bytes a line)
    pub boot: u32,              // where the core enters the image
    pub stack: u32,             // its initial sp, the top of a RAM region
    pub timing: Str,            // the simulator's cycle table: "c3" or "hazard3"
}

// The ESP32-C3's interrupt matrix by what its registers do
// (docs/manifest.md §24.3), for the startup that routes every source the
// program binds to a CPU line: source n's map register at map + 4 n takes
// the line, line l's priority is at priority + 4 l, and enable, kind (1:
// edge) and clear have a bit a line.
pub struct IrqMatrix {
    pub map: u32,
    pub enable: u32,
    pub kind: u32,
    pub clear: u32,
    pub priority: u32,
    pub threshold: u32,
}

// A RISC-V part whose HAL is the Arm family's (docs/manifest.md §24.4: the
// RV32 test parts, the RP2350's Hazard3 cores): the HAL enables an external
// interrupt by a store of its bit to an NVIC's set word (set + 4w enables
// interrupts 32w..32w+31) and disables it at the clear word; the RV32
// backend turns each such store into the stores to the controller's own
// enables (Xh3irq's meiea). Items IRQ_ENABLES: IrqEnables.
pub struct IrqEnables {
    pub set: u32,
    pub clear: u32,
}

// How a RISC-V part resets itself (docs/manifest.md §24.4), which the
// architecture does not say: a store of `value` to the register at `reg`
// (hal.cpu.restart, and the trap handler after a trap). Item RESET: Reset.
pub struct Reset {
    pub reg: u32,
    pub value: u32,
}

// A core of a part whose cores differ (docs/manifest.md §25): doc.pdf's
// `core lp { isa rv32imac, clock 20.mhz(), ram lp_sram, reaches
// [lp_sram], boot loaded_by(hp) via PMU, preset tier0 }`. CORES lists
// them, the core the image starts on first; a core block names one
// (`core lp { ... }`).
pub struct Core {
    pub name: Str,              // "hp", "lp": as `core NAME { }` writes it
    pub isa: Str,               // as Riscv.isa
    pub atomics: Str,           // as Riscv.atomics
    pub clock: Frequency,       // the core's own clock
    pub ram: Str,               // the region of MEMORY its data and stack live in
    pub code: Str,              // the region its code runs from
    pub reaches: [Str],         // the regions of MEMORY it can address
    pub vectors: u32,           // where its vector table goes; 0: where its program puts it
    pub boot: Str,              // "reset", or "loaded_by(NAME)": core NAME copies its image into `code` and starts it
    pub via: Str,               // what starts a loaded core: "PMU"; "" for a reset core
    pub tier: u8,               // the tier preset its program is compiled under (docs/deps.md §7)
    pub exec: Exec,             // the executor of its async fn main when nothing else says
    pub peripherals: [Str],     // the blocks of BLOCKS only this core may claim
}

// A region that is another's bytes again at a second address (the
// ESP32-C3's SRAM on its instruction and data buses, its flash in the
// instruction and data windows of the cache): `region` at its own start
// holds the bytes of `of`, of the same size.
pub struct Mirror {
    pub region: Str,
    pub of: Str,
}

// What a sleep mode of SLEEP does to the part beyond stopping it
// (docs/manifest.md §26): the regions of MEMORY that keep their bytes,
// and whether waking is a reset (doc.pdf: `mode DeepSleep { keeps
// [lp_sram], reset_on_wake, ... }`). A mode POWER does not list keeps
// everything and goes on after the sleep.
pub struct PowerMode {
    pub mode: Str,
    pub keeps: [Str],
    pub reset_on_wake: bool,
}

// How the startup tells a wake from a reset-on-wake sleep from every
// other boot (docs/power.md §3): the boot is such a wake when the word at
// `reg`, masked with `mask`, is `value` (the C3's RTC_CNTL_RESET_STATE,
// the C6's LP_CLKRST_RESET_CAUSE: the reset cause 5, a core's deep
// sleep). The kept statics are initialised at every other boot. Item
// WAKE_RESET: WakeReset.
pub struct WakeReset {
    pub reg: u32,
    pub mask: u32,
    pub value: u32,
}

// What a core another core loads needs beyond its CORES section
// (docs/manifest.md §25.1): where it starts when its loader starts it,
// the one interrupt line its peripherals share (its mcause), and the
// register whose bit k says that source k requests it, each source by
// its name in VECTORS ("" for a bit that names none). Item
// LOADED_CORES: [LoadedCore; N].
pub struct LoadedCore {
    pub name: Str,
    pub entry: u32,
    pub line: u8,
    pub status: u32,
    pub sources: [Str],
}

// core.NAME.start() (docs/cores.md §11): copies the image of core NAME's
// block, which the image holds as a flash constant, into the core's code
// region and starts it the way its CORES section says (via "PMU"), with
// the manifest's core_start. The argument is core.NAME of a core this
// one loads; the compiler emits the call.
#[intrinsic] pub fn start(target: Wake)

// The part's memory protection (docs/manifest.md §28, docs/security.md §2):
// what `[security] mpu = "guard"` programs at startup. `kind` names the
// unit: "pmsav8" (ARMv8-M's MPU), "pmsav6" (ARMv6-M's), "pmp" (RISC-V's
// physical memory protection); `regions` is how many regions (PMP: entries)
// it has, `granule` the bytes its regions are aligned to and the size of a
// guard. `rom_start` and `rom_size` are a boot ROM the image calls or reads
// (size 0: none), which the guards leave readable and executable.
pub struct Protect {
    pub kind: Str,
    pub regions: u8,
    pub granule: u32,
    pub rom_start: u32,
    pub rom_size: u32,
}

// The part's eFuse as the host reads it through the ROM loader
// (docs/manifest.md §29, docs/esp.md §14): the controller's register
// window, the blocks in order (block n is the n-th), every field, and the
// key purposes by number ("" for an unassigned one). Nothing here says
// how to write it.
pub struct Efuse {
    pub base: u32,
    pub size: u32,
    pub blocks: [EfuseBlock],
    pub fields: [EfuseField],
    pub purposes: [Str],
}

// A block: the read register of its first word, its words, the WR_DIS and
// RD_DIS bits that protect it (-1: none), and whether it is Reed-Solomon
// coded, so written once.
pub struct EfuseBlock {
    pub name: Str,
    pub addr: u32,
    pub words: u8,
    pub wr: i8,
    pub rd: i8,
    pub rs: bool,
}

// A field: its first bit within its block, its width, how its value reads
// ("bool", "uint", "parity", "purpose", "bytes", "mac"), the WR_DIS and
// RD_DIS bits that protect it (-1: none), and what it is.
pub struct EfuseField {
    pub name: Str,
    pub block: u8,
    pub bit: u16,
    pub width: u16,
    pub kind: Str,
    pub wr: i8,
    pub rd: i8,
    pub desc: Str,
}

// How a RISC-V part with more than one core starts the others
// (docs/manifest.md §24.10, docs/cores.md §6), what CORTEX.launch and
// CORTEX.stacks say of a Cortex-M part: the start method ("sio-fifo",
// implemented by the manifest's fn core_launch) and each core's initial
// sp, core 0's first (RISCV.stack). Item LAUNCH: Launch.
pub struct Launch {
    pub method: Str,
    pub stacks: [u32],
}

// The part's mask ROM as the simulator loads it (docs/manifest.md §30,
// docs/sim_esp.md §14): Espressif's ELF file of the ROM by its file name
// and SHA-256, and the regions of MEMORY its code and constants are in
// (a mirror of one is the same bytes). The program does not carry the
// ROM: the simulator loads it when the program calls into it. Item
// MASK_ROM: MaskRom.
pub struct MaskRom {
    pub file: Str,
    pub sha256: Str,
    pub regions: [Str],
}
