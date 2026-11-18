// ESP32-C3 (an ESP32-C3 SuperMini: one RV32IMC core at 160 MHz, 400 KB of
// SRAM, 4 MB of flash behind the cache, Wi-Fi 4 and BLE 5, a USB-Serial-
// JTAG port), from the ESP32-C3 Technical Reference Manual and ESP-IDF
// v5.2.1's soc/ headers (soc.h, interrupts.h, gpio_sig_map.h, reg_base.h).
// Its registers are regs.mt, generated from Espressif's SVD (docs/
// manifest.md §24.7); this file states the part's facts by what they do:
// the core, the memory map as the second-stage bootloader leaves it, the
// interrupt sources, the peripheral blocks the simulator models (docs/
// sim_esp.md), the sleep modes and the capability set. Addresses are bus
// addresses.

use hal.device.{Accel, Arch, Block, Caps, Device, Edge, Engine, ExtInt, Io, IrqMatrix, MaskRom, Memory, Mirror, Param, Pin, PowerMode, Pull, Region, Reset, Riscv, Sense, Sleep, Wake, WakeReset}

// clock: what clock_init() configures, the CPU on the 480 MHz PLL divided
// to 160 MHz; [target] clock = "80MHz" leaves it where the second stage
// put it. osc: the 40 MHz crystal. flash: the SuperMini's 4 MB, seen
// through the cache's instruction window (MEMORY); sram: the 384 KB the
// program has (the other 16 KB of the 400 are the instruction cache's).
pub const DEVICE: Device = Device {
    name: "esp32c3",
    arch: Arch.Rv32,
    osc: 40.mhz(),
    clock: 160.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x42000000, size: 4 * 1024 * 1024, page: 4096 },
    sram: Memory { start: 0x3FC80000, size: 384 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x60000000, bit_end: 0x60000000, end: 0x600D1000 },
    reserved: 0,
}

// The HAL's files for this part are the ESP family's (docs/manifest.md
// §19): hal.gpio is std/hal/gpio/gpio.esp.mt.
pub const FAMILY: Str = "esp"

// The capability set (docs/manifest.md §17): RAM for data stacks, the
// GDMA, the radio (RADIO says what it speaks) and the RMT for the program
// construct make it tier 2. No FPU (f32 is soft); code runs from flash
// through the cache, so cycle counts are bounded, not exact. The USB-
// Serial-JTAG is a fixed-function port, no USB device controller: usb is
// false.
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: true,
    dma: true,
    cores: 1,
    programs: "rmt",
    radio: true,
    usb: false,
}
pub const RADIO: [Str; 2] = ["wifi", "ble"]

// The engines of the accelerated traits (docs/manifest.md §27, docs/
// accel.md §4.4-§4.6): the SHA and AES accelerators in their typical
// (CPU-fed) mode and the random number generator's RNG_DATA. Each is a
// module of hal.accel that claims its constant below. No CRC engine: the
// C3 keeps the table. The RSA accelerator serves no trait yet.
pub const ACCEL: [Accel] = [
    Accel { name: "sha256", engine: "esp32c3_sha" },
    Accel { name: "aes128", engine: "esp32c3_aes" },
    Accel { name: "rng", engine: "esp32c3_rng" },
]

pub const SHA_ENGINE: Engine = Engine { id: 0 }
pub const AES_ENGINE: Engine = Engine { id: 1 }
pub const RNG_ENGINE: Engine = Engine { id: 2 }

// The core (docs/manifest.md §24): RV32IMC, no A extension, so Atomic<T>
// masks interrupts. Its interrupt controller is the interrupt matrix: 62
// peripheral sources (VECTORS[1 + n] is source n), each mapped to one of
// 31 CPU lines; mtvec is vectored only, its base 256-byte aligned, line
// l's entry 4 l bytes in. boot: where the core enters the image, the
// first instruction of the flash-mapped code (the address the image's
// header names as its entry, Phase 3 task 57; the simulator starts
// there). stack: under the ROM's own data at the top of the SRAM, which
// the ROM functions a radio blob calls still use (soc.h's
// SOC_ROM_STACK_START).
pub const RISCV: Riscv = Riscv {
    isa: "rv32imc",
    atomics: "masked",
    irqc: "c3",
    lines: 31,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x3FCDE710,
    timing: "c3",
}

// The interrupt matrix's registers by what they do (docs/manifest.md
// §24.3): source n's map register is at map + 4 n and takes the CPU line;
// line l's priority at priority + 4 l; the lines' enables, types (1: edge)
// and edge clears a bit a line; the threshold under which a line is masked.
pub const IRQ_MATRIX: IrqMatrix = IrqMatrix {
    map: 0x600C2000,
    enable: 0x600C2104,
    kind: 0x600C2108,
    clear: 0x600C210C,
    priority: 0x600C2114,
    threshold: 0x600C2194,
}

// How the part resets itself (docs/manifest.md §24.4): RTC_CNTL_OPTIONS0's
// sw_sys_rst, the digital system's reset, which ESP-IDF's
// esp_rom_software_reset_system() writes; hal.cpu.restart and a trap's end.
pub const RESET: Reset = Reset { reg: 0x60008000, value: 0x80000000 }

// The reset, then the interrupt sources by number (ESP-IDF's
// soc/interrupts.h, ETS_*_INTR_SOURCE, without the prefix and suffix).
pub const VECTORS: [Str; 63] = [
    "RESET",
    "WIFI_MAC",
    "WIFI_MAC_NMI",
    "WIFI_PWR",
    "WIFI_BB",
    "BT_MAC",
    "BT_BB",
    "BT_BB_NMI",
    "RWBT",
    "RWBLE",
    "RWBT_NMI",
    "RWBLE_NMI",
    "I2C_MASTER",
    "SLC0",
    "SLC1",
    "APB_CTRL",
    "UHCI0",
    "GPIO",
    "GPIO_NMI",
    "SPI1",
    "SPI2",
    "I2S1",
    "UART0",
    "UART1",
    "LEDC",
    "EFUSE",
    "TWAI",
    "USB_SERIAL_JTAG",
    "RTC_CORE",
    "RMT",
    "I2C_EXT0",
    "TIMER1_INTR",
    "TIMER2_INTR",
    "TG0_T0_LEVEL",
    "TG0_WDT_LEVEL",
    "TG1_T0_LEVEL",
    "TG1_WDT_LEVEL",
    "CACHE_IA",
    "SYSTIMER_TARGET0",
    "SYSTIMER_TARGET1",
    "SYSTIMER_TARGET2",
    "SPI_MEM_REJECT_CACHE",
    "ICACHE_PRELOAD0",
    "ICACHE_SYNC0",
    "APB_ADC",
    "DMA_CH0",
    "DMA_CH1",
    "DMA_CH2",
    "RSA",
    "AES",
    "SHA",
    "FROM_CPU_INTR0",
    "FROM_CPU_INTR1",
    "FROM_CPU_INTR2",
    "FROM_CPU_INTR3",
    "ASSIST_DEBUG",
    "DMA_APBPERI_PMS",
    "CORE0_IRAM0_PMS",
    "CORE0_DRAM0_PMS",
    "CORE0_PIF_PMS",
    "CORE0_PIF_PMS_SIZE",
    "BAK_PMS_VIOLATE",
    "CACHE_CORE0_ACS",
]

// The memory map as the second-stage bootloader leaves it (TRM "System
// and Memory"; soc.h). The flash is seen through the cache's MMU, 64 KB
// pages mapped from the image's start: an image byte at file offset X is
// at irom + X to execute and at drom + X to read, so drom is irom's bytes
// again (MIRRORS). A miss costs a 32-byte line read in quad I/O mode at
// 80 MHz, 84 clocks or 168 cycles of the 160 MHz core (the model's figure
// until a board measures it). The SRAM is on both buses: iram (to
// execute, and to copy #[ram] code to) is dram's bytes again. rtc_sram is
// the 8 KB of RTC fast memory, which deep sleep keeps (POWER). The first
// 16 KB of SRAM at 0x4037C000 are the instruction cache's. The mask ROM
// is 384 KB in two parts (the TRM's address map): rom0, 256 KB at
// 0x40000000 on the instruction bus, and rom1, 128 KB at 0x40040000,
// which the data bus sees again at 0x3FF00000 (drom1). Its contents are
// Espressif's (MASK_ROM), loaded by the simulator when a program calls
// into it.
pub const MEMORY: [Region; 8] = [
    Region { name: "drom", start: 0x3C000000, size: 4 * 1024 * 1024, access: "r", cost: 1, wait: 0, miss: 168, line: 32 },
    Region { name: "dram", start: 0x3FC80000, size: 384 * 1024, access: "rw", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "iram", start: 0x40380000, size: 384 * 1024, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "irom", start: 0x42000000, size: 4 * 1024 * 1024, access: "rx", cost: 1, wait: 0, miss: 168, line: 32 },
    Region { name: "rtc_sram", start: 0x50000000, size: 8 * 1024, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "rom0", start: 0x40000000, size: 256 * 1024, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "rom1", start: 0x40040000, size: 128 * 1024, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "drom1", start: 0x3FF00000, size: 128 * 1024, access: "r", cost: 1, wait: 0, miss: 0, line: 0 },
]
pub const MIRRORS: [Mirror; 3] = [
    Mirror { region: "drom", of: "irom" },
    Mirror { region: "iram", of: "dram" },
    Mirror { region: "drom1", of: "rom1" },
]

// The mask ROM of the chip revisions v0.3 and v0.4 (ECO3; the SuperMini's
// are v0.4, and the ROM symbol files of vendor/esp32c3/rom/ are that
// ROM's): esp32c3_rev3_rom.elf from Espressif's esp-rom-elfs release
// 20241011, the one ESP-IDF v5.4.1 names (vendor/esp32c3/README.md). Its
// code and constants fill rom0 and rom1; its data's initial values go to
// the top of SRAM, above RISCV.stack (docs/sim_esp.md §14).
pub const MASK_ROM: MaskRom = MaskRom {
    file: "esp32c3_rev3_rom.elf",
    sha256: "19ac22e08707df926fb0cf4c54795d4067b983fae8635f396ded173a6d78fc3c",
    regions: ["rom0", "rom1"],
}

// The peripheral blocks by what they are (docs/sim_esp.md): `irq` is a
// block's interrupt source, `unit` a UART's number (its signals in the
// GPIO matrix: 6 for UART0, 9 for UART1), `hz` a clock it counts on.
// The IO MUX has a register a pin of the GPIO block; its `gpio0` is the pins whose function 0 is the GPIO matrix
// (GPIO0..3, 8..11, 18, 19; function 1 is on every pin), `txd` and `rxd`
// UART0's pins on function 0 (io_mux_reg.h). espregs is a register file
// that keeps what is written: the watchdogs, the cache and the bus control,
// which a startup writes and nothing in the simulator depends on; APB_CTRL's
// `rng` is the offset of RNG_DATA in it. The crypto blocks' `clk` is
// their bit of SYSTEM_PERIP_CLK_EN1, `rst` the bits of PERIP_RST_EN1 that
// hold them in reset: AES with the digital signature's, SHA with the
// digital signature's and the HMAC's (ESP-IDF's periph_ctrl). EFUSE is a
// register file too: it reads 0, a blank eFuse's words (the MAC address
// 00:00:00:00:00:00; mote fuse reads a board's, docs/esp.md §14). WIFI_MAC
// is the Wi-Fi MAC's registers, where libpp.a's hal_* functions read and
// write (an address range reg_base.h names no other block for): espradio,
// whose first access ends the run, "the program reached the radio"
// (docs/sim_esp.md §16). RTC_CNTL's `hz` is the simulated RC_SLOW: 150 kHz,
// not the nominal 136 kHz (ESP-IDF's rtc_time.c calls it "the 150k RTC
// clock"; a SuperMini's measured about 149 kHz through wake_every), so a
// program that does not calibrate it sleeps short in the simulator too.
// TIMG0 is esptimg: a register file with the slow clock's calibration
// against the crystal (`xtal`, docs/sim_esp.md §15.1.1). USB_DEVICE's `attach` and `open` (microseconds)
// are its host across a deep sleep (docs/sim_esp.md §8.1): the device
// leaves the bus while the part sleeps; after the wake the host sends its
// first SOF `attach` later (USB 2.0 §7.1.7.3 and §7.1.7.5: a 100 ms
// debounce, then a reset of at least 10 ms) and has its port open `open`
// after that (its enumeration, its driver, the monitor's reopen, docs/
// flash.md §11.3: a stand-in, not measured).
pub const BLOCKS: [Block; 18] = [
    Block { model: "espuart", name: "UART0", base: 0x60000000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 21 }, Param { key: "unit", value: 0 }, Param { key: "signal", value: 6 }] },
    Block { model: "espgpio", name: "GPIO", base: 0x60004000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 16 }, Param { key: "pins", value: 22 }] },
    Block { model: "esprtc", name: "RTC_CNTL", base: 0x60008000, size: 0x400, cost: 1, wait: 0, params: [Param { key: "reset", value: 0x0 }, Param { key: "reset_mask", value: 0x80000000 }, Param { key: "hz", value: 150_000 }, Param { key: "kept", value: 1 }] },
    Block { model: "espregs", name: "EFUSE", base: 0x60008800, size: 0x200, cost: 1, wait: 0, params: [] },
    Block { model: "espiomux", name: "IO_MUX", base: 0x60009000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "gpio0", value: 0x000C0F0F }, Param { key: "txd", value: 21 }, Param { key: "rxd", value: 20 }] },
    Block { model: "espuart", name: "UART1", base: 0x60010000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 22 }, Param { key: "unit", value: 1 }, Param { key: "signal", value: 9 }] },
    Block { model: "espi2c", name: "I2C0", base: 0x60013000, size: 0x200, cost: 1, wait: 0, params: [Param { key: "irq", value: 29 }, Param { key: "scl", value: 53 }, Param { key: "sda", value: 54 }, Param { key: "hz", value: 40_000_000 }] },
    Block { model: "esptimg", name: "TIMG0", base: 0x6001F000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "xtal", value: 40_000_000 }] },
    Block { model: "espregs", name: "TIMG1", base: 0x60020000, size: 0x100, cost: 1, wait: 0, params: [] },
    Block { model: "systimer", name: "SYSTIMER", base: 0x60023000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 37 }, Param { key: "hz", value: 16_000_000 }] },
    Block { model: "espradio", name: "WIFI_MAC", base: 0x60033000, size: 0x5000, cost: 1, wait: 0, params: [] },
    Block { model: "espregs", name: "APB_CTRL", base: 0x60026000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "rng", value: 0xB0 }] },
    Block { model: "espaes", name: "AES", base: 0x6003A000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "clk", value: 0x2 }, Param { key: "rst", value: 0x12 }] },
    Block { model: "espsha", name: "SHA", base: 0x6003B000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "clk", value: 0x4 }, Param { key: "rst", value: 0x34 }] },
    Block { model: "usbjtag", name: "USB_DEVICE", base: 0x60043000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 26 }, Param { key: "attach", value: 110_000 }, Param { key: "open", value: 300_000 }] },
    Block { model: "espsys", name: "SYSTEM", base: 0x600C0000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "xtal", value: 40_000_000 }] },
    Block { model: "intmatrix", name: "INTERRUPT_CORE0", base: 0x600C2000, size: 0x800, cost: 1, wait: 0, params: [] },
    Block { model: "espregs", name: "EXTMEM", base: 0x600C4000, size: 0x1000, cost: 1, wait: 0, params: [] },
]

// GPIO0..GPIO21. On the SuperMini GPIO8 is the LED (active low), GPIO9
// the BOOT button, GPIO18 and GPIO19 the USB-Serial-JTAG's D- and D+,
// GPIO20 and GPIO21 UART0's RX and TX, and GPIO12..GPIO17 the flash.
pub const GPIO0: Pin = Pin { port: b'0', bit: 0 }
pub const GPIO1: Pin = Pin { port: b'0', bit: 1 }
pub const GPIO2: Pin = Pin { port: b'0', bit: 2 }
pub const GPIO3: Pin = Pin { port: b'0', bit: 3 }
pub const GPIO4: Pin = Pin { port: b'0', bit: 4 }
pub const GPIO5: Pin = Pin { port: b'0', bit: 5 }
pub const GPIO6: Pin = Pin { port: b'0', bit: 6 }
pub const GPIO7: Pin = Pin { port: b'0', bit: 7 }
pub const GPIO8: Pin = Pin { port: b'0', bit: 8 }
pub const GPIO9: Pin = Pin { port: b'0', bit: 9 }
pub const GPIO10: Pin = Pin { port: b'0', bit: 10 }
pub const GPIO11: Pin = Pin { port: b'0', bit: 11 }
pub const GPIO12: Pin = Pin { port: b'0', bit: 12 }
pub const GPIO13: Pin = Pin { port: b'0', bit: 13 }
pub const GPIO14: Pin = Pin { port: b'0', bit: 14 }
pub const GPIO15: Pin = Pin { port: b'0', bit: 15 }
pub const GPIO16: Pin = Pin { port: b'0', bit: 16 }
pub const GPIO17: Pin = Pin { port: b'0', bit: 17 }
pub const GPIO18: Pin = Pin { port: b'0', bit: 18 }
pub const GPIO19: Pin = Pin { port: b'0', bit: 19 }
pub const GPIO20: Pin = Pin { port: b'0', bit: 20 }
pub const GPIO21: Pin = Pin { port: b'0', bit: 21 }

// Every GPIO interrupts on the one source GPIO, at a level or an edge of
// either direction or both (GPIO_PINn's int_type, TRM "IO MUX and GPIO
// Matrix").
pub const INTERRUPTS: [ExtInt; 1] = [
    ExtInt {
        vector: "GPIO",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [GPIO0, GPIO1, GPIO2, GPIO3, GPIO4, GPIO5, GPIO6, GPIO7, GPIO8, GPIO9, GPIO10,
            GPIO11, GPIO12, GPIO13, GPIO14, GPIO15, GPIO16, GPIO17, GPIO18, GPIO19, GPIO20,
            GPIO21],
    },
]

// The names a program uses for the facts above (docs/manifest.md §9).
pub const pullup: Pull = Pull.Up
pub const pulldown: Pull = Pull.Down
pub const low: Edge = Edge.Low
pub const change: Edge = Edge.Change
pub const falling: Edge = Edge.Falling
pub const rising: Edge = Edge.Rising

// The wake sources, after their vectors (docs/manifest.md §9).
pub const WIFI_MAC: Wake = Wake { vector: 1 }
pub const WIFI_MAC_NMI: Wake = Wake { vector: 2 }
pub const WIFI_PWR: Wake = Wake { vector: 3 }
pub const WIFI_BB: Wake = Wake { vector: 4 }
pub const BT_MAC: Wake = Wake { vector: 5 }
pub const BT_BB: Wake = Wake { vector: 6 }
pub const BT_BB_NMI: Wake = Wake { vector: 7 }
pub const RWBT: Wake = Wake { vector: 8 }
pub const RWBLE: Wake = Wake { vector: 9 }
pub const RWBT_NMI: Wake = Wake { vector: 10 }
pub const RWBLE_NMI: Wake = Wake { vector: 11 }
pub const I2C_MASTER: Wake = Wake { vector: 12 }
pub const SLC0: Wake = Wake { vector: 13 }
pub const SLC1: Wake = Wake { vector: 14 }
pub const APB_CTRL: Wake = Wake { vector: 15 }
pub const UHCI0: Wake = Wake { vector: 16 }
pub const GPIO: Wake = Wake { vector: 17 }
pub const GPIO_NMI: Wake = Wake { vector: 18 }
pub const SPI1: Wake = Wake { vector: 19 }
pub const SPI2: Wake = Wake { vector: 20 }
pub const I2S1: Wake = Wake { vector: 21 }
pub const UART0: Wake = Wake { vector: 22 }
pub const UART1: Wake = Wake { vector: 23 }
pub const LEDC: Wake = Wake { vector: 24 }
pub const EFUSE: Wake = Wake { vector: 25 }
pub const TWAI: Wake = Wake { vector: 26 }
pub const USB_SERIAL_JTAG: Wake = Wake { vector: 27 }
pub const RTC_CORE: Wake = Wake { vector: 28 }
pub const RMT: Wake = Wake { vector: 29 }
pub const I2C_EXT0: Wake = Wake { vector: 30 }
pub const TIMER1_INTR: Wake = Wake { vector: 31 }
pub const TIMER2_INTR: Wake = Wake { vector: 32 }
pub const TG0_T0_LEVEL: Wake = Wake { vector: 33 }
pub const TG0_WDT_LEVEL: Wake = Wake { vector: 34 }
pub const TG1_T0_LEVEL: Wake = Wake { vector: 35 }
pub const TG1_WDT_LEVEL: Wake = Wake { vector: 36 }
pub const CACHE_IA: Wake = Wake { vector: 37 }
pub const SYSTIMER_TARGET0: Wake = Wake { vector: 38 }
pub const SYSTIMER_TARGET1: Wake = Wake { vector: 39 }
pub const SYSTIMER_TARGET2: Wake = Wake { vector: 40 }
pub const SPI_MEM_REJECT_CACHE: Wake = Wake { vector: 41 }
pub const ICACHE_PRELOAD0: Wake = Wake { vector: 42 }
pub const ICACHE_SYNC0: Wake = Wake { vector: 43 }
pub const APB_ADC: Wake = Wake { vector: 44 }
pub const DMA_CH0: Wake = Wake { vector: 45 }
pub const DMA_CH1: Wake = Wake { vector: 46 }
pub const DMA_CH2: Wake = Wake { vector: 47 }
pub const RSA: Wake = Wake { vector: 48 }
pub const AES: Wake = Wake { vector: 49 }
pub const SHA: Wake = Wake { vector: 50 }
pub const FROM_CPU_INTR0: Wake = Wake { vector: 51 }
pub const FROM_CPU_INTR1: Wake = Wake { vector: 52 }
pub const FROM_CPU_INTR2: Wake = Wake { vector: 53 }
pub const FROM_CPU_INTR3: Wake = Wake { vector: 54 }
pub const ASSIST_DEBUG: Wake = Wake { vector: 55 }
pub const DMA_APBPERI_PMS: Wake = Wake { vector: 56 }
pub const CORE0_IRAM0_PMS: Wake = Wake { vector: 57 }
pub const CORE0_DRAM0_PMS: Wake = Wake { vector: 58 }
pub const CORE0_PIF_PMS: Wake = Wake { vector: 59 }
pub const CORE0_PIF_PMS_SIZE: Wake = Wake { vector: 60 }
pub const BAK_PMS_VIOLATE: Wake = Wake { vector: 61 }
pub const CACHE_CORE0_ACS: Wake = Wake { vector: 62 }

// The sleep modes (docs/manifest.md §10, §26; TRM "Low-power Management").
// Idle is wfi: every clock runs and every interrupt wakes the core.
// LightSleep stops the clocks and keeps all memory; the RTC (its timer),
// a GPIO or UART0's RX wake it and the program goes on. DeepSleep powers
// the core and the SRAM down: only rtc_sram keeps its bytes and waking is
// a reset (reset_on_wake), from the RTC timer or GPIO0..GPIO5.
pub enum Mode { Idle, LightSleep, DeepSleep }

pub const SLEEP: [Sleep; 3] = [
    Sleep {
        mode: "Idle",
        wake_on: [WIFI_MAC, WIFI_MAC_NMI, WIFI_PWR, WIFI_BB, BT_MAC, BT_BB, BT_BB_NMI, RWBT, RWBLE,
            RWBT_NMI, RWBLE_NMI, I2C_MASTER, SLC0, SLC1, APB_CTRL, UHCI0, GPIO, GPIO_NMI, SPI1,
            SPI2, I2S1, UART0, UART1, LEDC, EFUSE, TWAI, USB_SERIAL_JTAG, RTC_CORE, RMT,
            I2C_EXT0, TIMER1_INTR, TIMER2_INTR, TG0_T0_LEVEL, TG0_WDT_LEVEL, TG1_T0_LEVEL,
            TG1_WDT_LEVEL, CACHE_IA, SYSTIMER_TARGET0, SYSTIMER_TARGET1, SYSTIMER_TARGET2,
            SPI_MEM_REJECT_CACHE, ICACHE_PRELOAD0, ICACHE_SYNC0, APB_ADC, DMA_CH0, DMA_CH1,
            DMA_CH2, RSA, AES, SHA, FROM_CPU_INTR0, FROM_CPU_INTR1, FROM_CPU_INTR2,
            FROM_CPU_INTR3, ASSIST_DEBUG, DMA_APBPERI_PMS, CORE0_IRAM0_PMS, CORE0_DRAM0_PMS,
            CORE0_PIF_PMS, CORE0_PIF_PMS_SIZE, BAK_PMS_VIOLATE, CACHE_CORE0_ACS],
    },
    Sleep { mode: "LightSleep", wake_on: [GPIO, UART0, RTC_CORE] },
    Sleep { mode: "DeepSleep", wake_on: [GPIO, RTC_CORE] },
]
pub const POWER: [PowerMode; 2] = [
    PowerMode { mode: "LightSleep", keeps: ["dram", "rtc_sram"], reset_on_wake: false },
    PowerMode { mode: "DeepSleep", keeps: ["rtc_sram"], reset_on_wake: true },
]

// How the startup tells a wake from deep sleep (docs/power.md §3):
// RTC_CNTL_RESET_STATE's reset_cause_procpu is 5, DEEPSLEEP_RESET (ESP-IDF's
// soc/reset_reasons.h), after the core's deep sleep and at no other boot.
pub const WAKE_RESET: WakeReset = WakeReset { reg: 0x60008038, mask: 0x3F, value: 5 }

// The default console (docs/manifest.md §24.8): the deferred log goes out
// of the USB-Serial-JTAG port, hal.usbjtag's UartTx.
pub const CONSOLE: Str = "usb-serial-jtag"

// ---- the clock, the watchdogs ----------------------------------------------------

// What the startup calls before main (docs/manifest.md §16.3's hook, on
// this part): the second-stage bootloader left the CPU on the PLL at 80
// MHz with the RTC watchdog running and the super watchdog fed by the ROM;
// this turns the watchdogs off and takes the CPU to DEVICE.clock. The
// write-protect keys are ESP-IDF's (wdt_ll.h's WDT_LL_KEY 0x50D83AA1 and
// its super-watchdog key 0x8F1D312A), as recalled, not yet checked on a
// board. pll_freq_sel 1 is the 480 MHz PLL, cpuperiod_sel 1 its sixth
// (80 MHz) doubled, 160 MHz; soc_clk_sel 1 the PLL.
pub fn clock_init() {
    RTC_CNTL_WDTWPROTECT = 0x50D83AA1
    RTC_CNTL_WDTCONFIG0 = 0
    RTC_CNTL_WDTWPROTECT = 0
    RTC_CNTL_SWD_WPROTECT = 0x8F1D312A
    RTC_CNTL_SWD_CONF.swd_auto_feed_en = 1
    RTC_CNTL_SWD_WPROTECT = 0
    TIMG0_WDTWPROTECT = 0x50D83AA1
    TIMG0_WDTCONFIG0 = 0
    TIMG0_WDTWPROTECT = 0
    SYSTEM_CPU_PER_CONF.pll_freq_sel = 1
    SYSTEM_CPU_PER_CONF.cpuperiod_sel = if DEVICE.clock / 1.hz() == 160_000_000 { 1 } else { 0 }
    SYSTEM_SYSCLK_CONF.soc_clk_sel = 1
}

// ---- what the executors and the HAL find here (docs/manifest.md §14) ---------------

// SYSTIMER's unit 0 counts 16 MHz ticks in 52 bits from reset; its value
// is read by asking for a snapshot (UNIT0_OP's update) and waiting for it.
fn systimer_ticks() -> u64 {
    SYSTIMER_UNIT0_OP = 1 << 30
    while SYSTIMER_UNIT0_OP.timer_unit0_value_valid == 0 {}
    (SYSTIMER_UNIT0_VALUE_HI as u64) << 32 | SYSTIMER_UNIT0_VALUE_LO as u64
}

// Comparator 0 at `ticks`, one shot on unit 0, working.
fn systimer_target0(ticks: u64) {
    SYSTIMER_TARGET0_CONF = 0
    SYSTIMER_TARGET0_HI = (ticks >> 32) as u32 & 0xFFFFF
    SYSTIMER_TARGET0_LO = ticks as u32
    SYSTIMER_COMP0_LOAD = 1
    SYSTIMER_CONF.target0_work_en = 1
}

// SYSTIMER clocked and out of reset, comparator 0's interrupt on at the
// block. Routing the source SYSTIMER_TARGET0 to a CPU line is the
// startup's, for every source the program binds (IRQ_MATRIX).
fn systimer_on() {
    SYSTEM_PERIP_CLK_EN0.systimer_clk_en = 1
    SYSTEM_PERIP_RST_EN0.systimer_rst = 0
    SYSTIMER_CONF.clk_en = 1
    SYSTIMER_INT_CLR = 1
    SYSTIMER_INT_ENA.target0_int_ena = 1
}

// [std] tick (docs/exec.md §14.4): the tick in microseconds, 0 when
// mote.toml gives none.
pub const STD_TICK_US: u32 = 0

// The micro executor's tick (docs/manifest.md §14): comparator 0 every
// EXEC_TICK_US, in the comparator's period mode, so it does not drift.
pub const EXEC_TICK_US: u32 = if STD_TICK_US == 0 { 1000 } else { STD_TICK_US }

pub fn exec_tick() {
    systimer_on()
    SYSTIMER_TARGET0_CONF = 1 << 30 | EXEC_TICK_US * 16
    SYSTIMER_COMP0_LOAD = 1
    SYSTIMER_CONF.target0_work_en = 1
}

pub fn tick_start() {
    if SYSTIMER_INT_ENA.target0_int_ena == 0 { exec_tick() }
}

#[isr_safe]
pub fn exec_tick_ack() { SYSTIMER_INT_CLR = 1 }

pub fn tick_us() -> u32 { (systimer_ticks() >> 4) as u32 }
pub fn tick_armed() -> bool { SYSTIMER_INT_ENA.target0_int_ena == 1 }

// The full executor's clock (docs/exec.md §14.4): the count in
// microseconds (its low word), and comparator 0 as the alarm that wakes
// it when the count reaches `at`.
pub fn exec_clock() { systimer_on() }

pub fn exec_now() -> u32 { (systimer_ticks() >> 4) as u32 }

pub fn exec_alarm(at: u32) {
    let now = systimer_ticks()
    let ahead = at -% (now >> 4) as u32
    systimer_target0(now + ahead as u64 * 16)
}

#[isr_safe]
pub fn exec_alarm_ack() { SYSTIMER_INT_CLR = 1 }

// ---- UART0's and I2C0's clocks and signals (hal.uart's and hal.i2c's esp files) ----

// UART0 clocked and out of reset, its core clock the APB clock (80 MHz on
// the PLL), undivided: UART0_SCLK_HZ is what CLKDIV divides.
pub const UART0_SCLK_HZ: u32 = 80_000_000

pub fn uart0_clock() {
    SYSTEM_PERIP_CLK_EN0.uart_clk_en = 1
    SYSTEM_PERIP_RST_EN0.uart_rst = 0
    UART0_CLK_CONF = 1 << 25 | 1 << 24 | 1 << 22 | 1 << 20   // rx_sclk_en, tx_sclk_en, sclk_en, sclk_sel 1 (APB)
}

// What the UART's configuration needs after it is written: nothing on
// the C3, whose registers take effect at once.
pub fn uart0_update() {}

// A signal's input from pin `bit` through the matrix (FUNCn_IN_SEL_CFG's
// sel is bit 6, in_sel bits 0..4 on the C3).
pub const IN_SEL_ON: u32 = 1 << 6

// I2C0 clocked and out of reset, its clock the 40 MHz crystal, undivided.
pub fn i2c0_clock() {
    SYSTEM_PERIP_CLK_EN0.i2c_ext0_clk_en = 1
    SYSTEM_PERIP_RST_EN0.i2c_ext0_rst = 0
    I2C0_CLK_CONF = 1 << 21          // sclk_active; sclk_sel 0, the crystal, undivided
}

// I2CEXT0_SCL and I2CEXT0_SDA in the GPIO matrix (gpio_sig_map.h), their
// inputs from the lines' pins.
pub const I2C0_SCL_SIGNAL: u32 = 53
pub const I2C0_SDA_SIGNAL: u32 = 54

pub fn i2c0_inputs(sda: u8, scl: u8) {
    GPIO_FUNC54_IN_SEL_CFG = IN_SEL_ON | sda as u32
    GPIO_FUNC53_IN_SEL_CFG = IN_SEL_ON | scl as u32
}

// ---- deep sleep and its wake (hal.power's esp file, docs/power.md) -----------------
//
// Sources (docs/power.md §2.1): ESP-IDF v5.4.1's esp_hw_support (sleep_modes.c's
// esp_deep_sleep_start and esp_sleep_start; port/esp32c3/rtc_init.c's rtc_init;
// port/esp32c3/rtc_sleep.c's rtc_sleep_get_default_config, rtc_sleep_init,
// rtc_sleep_low_init and rtc_deep_sleep_start; port/esp32c3/rtc_clk.c's
// rtc_clk_cpu_freq_set_xtal), hal/esp32c3/include/hal/rtc_cntl_ll.h,
// soc/esp32c3/register/soc/rtc_cntl_reg.h for the bits, soc/rtc.h for the
// wake enables, and Espressif's SVD for the registers' reset values.

// The RTC's slow clock, RC_SLOW, which counts the RTC's main timer while
// the part sleeps: 136 kHz nominal (clk_tree_defs.h's
// SOC_CLK_RC_SLOW_FREQ_APPROX), but far from it on a part (a SuperMini's ran
// about 149 kHz), so it is calibrated against the crystal before each alarm
// is set (rtc_slow_period); the nominal value is the fallback when the
// calibration times out.
pub const RTC_SLOW_HZ: u64 = 136_000

// ESP-IDF's rtc_clk_cal(RTC_CAL_RTC_MUX, 1024) (port/esp32c3/rtc_time.c,
// rtc_clk_cal_internal): TIMG0 counts the 40 MHz crystal's cycles in 1024
// cycles of the slow clock (about 7 ms). The registers are
// timer_group_reg.h's: RTCCALICFG's start_cycling, clk_sel (0: RTC_MUX, the
// slow clock), rdy, max and start; RTCCALICFG1's value; RTCCALICFG2's
// timeout and timeout_thres (RTC_SLOW_CLK_150K_CAL_TIMEOUT_THRES: cycles <<
// 10). The answer is the slow clock's period in microseconds with 19
// fractional bits (RTC_CLK_CAL_FRACT), rounded as rtc_clk_cal rounds it.
const CAL_CYCLES: u64 = 1024
const CAL_FRACT: u64 = 19
const XTAL_MHZ: u64 = 40

fn rtc_slow_period() -> u64 {
    // a cycling calibration may be running (the reset value): a threshold
    // of 1 ends it at once
    if TIMG0_RTCCALICFG.rtc_cali_start_cycling == 1 {
        TIMG0_RTCCALICFG2.rtc_cali_timeout_thres = 1
        while TIMG0_RTCCALICFG.rtc_cali_rdy == 0 && TIMG0_RTCCALICFG2.rtc_cali_timeout == 0 {}
    }
    TIMG0_RTCCALICFG.rtc_cali_clk_sel = 0
    TIMG0_RTCCALICFG.rtc_cali_start_cycling = 0
    TIMG0_RTCCALICFG.rtc_cali_max = CAL_CYCLES as u32
    TIMG0_RTCCALICFG2.rtc_cali_timeout_thres = (CAL_CYCLES << 10) as u32
    TIMG0_RTCCALICFG.rtc_cali_start = 0
    TIMG0_RTCCALICFG.rtc_cali_start = 1
    var xtal: u64 = 0
    loop {
        if TIMG0_RTCCALICFG.rtc_cali_rdy == 1 {
            xtal = TIMG0_RTCCALICFG1.rtc_cali_value as u64
            break
        }
        if TIMG0_RTCCALICFG2.rtc_cali_timeout == 1 { break }
    }
    TIMG0_RTCCALICFG.rtc_cali_start = 0
    let divider = XTAL_MHZ * CAL_CYCLES
    if xtal == 0 { return (1_000_000 << CAL_FRACT) / RTC_SLOW_HZ }
    ((xtal << CAL_FRACT) + divider / 2 - 1) / divider
}

// rtc_time_us_to_slowclk: `d` in cycles of the calibrated slow clock.
fn rtc_ticks(d: Duration) -> u64 { (d / 1.us() << CAL_FRACT) / rtc_slow_period() }

// RTC_CNTL's wake enables (soc/rtc.h: RTC_GPIO_TRIG_EN bit 2,
// RTC_TIMER_TRIG_EN bit 3), the same bits in SLP_WAKEUP_CAUSE.
const WAKE_GPIO: u32 = 1 << 2
const WAKE_TIMER: u32 = 1 << 3

// The RTC's main timer, 48 bits of RC_SLOW cycles from power-on
// (rtc_cntl_ll_get_rtc_time: TIME_UPDATE, then TIME_LOW0 and TIME_HIGH0).
fn rtc_now() -> u64 {
    RTC_CNTL_TIME_UPDATE = 1 << 31
    (RTC_CNTL_TIME_HIGH0.timer_value0_high as u64) << 32 | RTC_CNTL_TIME_LOW0 as u64
}

// The main timer's alarm at count `at` (rtc_cntl_ll_set_wakeup_timer:
// SLP_TIMER0 and SLP_TIMER1, MAIN_TIMER_INT_CLR, then main_timer_alarm_en).
fn rtc_alarm_at(at: u64) {
    RTC_CNTL_SLP_TIMER0 = at as u32
    RTC_CNTL_SLP_TIMER1 = (at >> 32) as u32 & 0xFFFF
    RTC_CNTL_INT_CLR_RTC = 1 << 10   // main_timer_int_clr
    RTC_CNTL_SLP_TIMER1 = (at >> 32) as u32 & 0xFFFF | 1 << 16   // main_timer_alarm_en
}

// The timer wake `d` from now: the main timer's alarm.
pub fn rtc_alarm(d: Duration) {
    let ticks = rtc_ticks(d)
    rtc_alarm_at(rtc_now() + ticks)
}

// The timer wake one `period` after the last alarm (hal.power's wake_every):
// SLP_TIMER0/1 are RTC registers, which a deep sleep's reset leaves as
// they were, so they still hold the alarm that ended the sleep; when that
// is not at least a thousandth of a period ahead (a cold boot, or a period missed),
// one period from now.
pub fn rtc_alarm_every(period: Duration) {
    let step = rtc_ticks(period)
    let now = rtc_now()
    var at = (RTC_CNTL_SLP_TIMER1.slp_val_hi as u64) << 32 | RTC_CNTL_SLP_TIMER0 as u64
    at = at + step
    if at <= now + step / 1000 { at = now + step }
    rtc_alarm_at(at)
}

// Deep sleep, as ESP-IDF's esp_deep_sleep_start does it on the C3, with
// the flags it gives a deep sleep (PD_DIG, PD_VDDSDIO, PD_INT_8M, PD_XTAL,
// PD_WIFI, PD_BT, NO_ULTRA_LOW) and no rejection. The part wakes through a
// reset; should the sleep not happen after all (a rejection, or the
// digital domain held up), the wake or the rejection ends the wait and a
// software reset follows, so the program starts again either way.
pub fn deep_sleep(wake_on: [Wake; ..8]) -> never {
    var ena: u32 = 0
    for w in wake_on {
        if w.vector == RTC_CORE.vector { ena = ena | WAKE_TIMER }
        if w.vector == GPIO.vector { ena = ena | WAKE_GPIO }
    }
    // rtc_clk_cpu_freq_set_xtal: the CPU on the crystal, the divider to 1
    // first (SYSCLK_CONF's pre_div_cnt, bits 0..9), then the source
    // (soc_clk_sel, bits 10..11, 0); the PLL powered down
    // (clk_ll_bbpll_disable: OPTIONS0's bb_i2c_force_pd 6, bbpll_i2c_force_pd
    // 8, bbpll_force_pd 10), and from rtc_sleep_init bb_i2c_force_pu (7) and
    // xtl_force_pu (13) off
    SYSTEM_SYSCLK_CONF = SYSTEM_SYSCLK_CONF as u32 & ~0x3FF
    SYSTEM_SYSCLK_CONF = SYSTEM_SYSCLK_CONF as u32 & ~0xC00
    RTC_CNTL_OPTIONS0 = RTC_CNTL_OPTIONS0 as u32 & ~(1 << 7 | 1 << 13) | (1 << 6 | 1 << 8 | 1 << 10)
    // DIG_PWC. rtc_init's power control (pwrctl_init), which only ESP-IDF's
    // application startup runs, clears the forces that hold the digital
    // domains up, set at reset (0x00555010): dg_wrap_force_pu 20, wifi 18,
    // bt 12, cpu_top 22, dg_peri 14. With dg_wrap_force_pu left set,
    // sleep_en is a light sleep: no power-down, no reset (docs/power.md
    // §2.1). rtc_sleep_init's deep-sleep configuration: wifi_pd_en 30,
    // bt_pd_en 27, dg_wrap_pd_en 31 on, cpu_top_pd_en 29 and dg_peri_pd_en
    // 28 off, lslp_mem_force_pu 4 and fastmem_force_lpu 16 on.
    RTC_CNTL_DIG_PWC = RTC_CNTL_DIG_PWC as u32 & ~(1 << 12 | 1 << 14 | 1 << 18 | 1 << 20 | 1 << 22 | 1 << 28 | 1 << 29) |
        (1 << 4 | 1 << 16 | 1 << 27 | 1 << 30 | 1 << 31)
    // DIG_ISO: rtc_init's and rtc_sleep_init's forces off (reset
    // 0xAA805080): dg_wrap_force_noiso 31, wifi 29, cpu_top 27, dg_peri 25,
    // bt 23, dg_pad_force_unhold 14, dg_pad_force_noiso 12
    RTC_CNTL_DIG_ISO = RTC_CNTL_DIG_ISO as u32 & ~(1 << 12 | 1 << 14 | 1 << 23 | 1 << 25 | 1 << 27 | 1 << 29 | 1 << 31)
    // BIAS_CONF: dbg_atten_monitor (22..25), bias_sleep_monitor (17) and
    // pd_cur_monitor (15) 0; bias_sleep_deep_slp (16) and pd_cur_deep_slp
    // (14) 1, as a sleep without the crystal has them. ESP-IDF sets
    // dbg_atten_deep_slp (18..21) to 15 together with the RTC regulator's
    // sleep voltage over the analog I2C bus (I2C_DIG_REG's
    // EXT_RTC_DREG_SLEEP 25, a ROM call this does not make); without that
    // write it stays at its reset value 0, "no drop", ESP-IDF's own choice
    // for its RC_FAST and ECO2 cases (docs/power.md §2.1).
    RTC_CNTL_BIAS_CONF = RTC_CNTL_BIAS_CONF as u32 & ~(0xF << 22 | 1 << 17 | 1 << 15) | (1 << 16 | 1 << 14)
    // ANA_CONF: pll_i2c_pu 31, ckgen_i2c_pu 30, rfrx_pbus_pu 28,
    // txrf_i2c_pu 27 off; the RTC regulator forced up (RTC_CNTL's
    // regulator_force_pu 31); CLK_CONF: ck8m_force_pu 26, ck8m_force_nogating
    // 16, xtal_global_force_nogating 28 off; SDIO_CONF: sdio_force 22 off,
    // sdio_reg_pd_en 21 on
    RTC_CNTL_ANA_CONF = RTC_CNTL_ANA_CONF as u32 & ~(1 << 27 | 1 << 28 | 1 << 30 | 1 << 31)
    RTC_CNTL_RTC_CNTL = RTC_CNTL_RTC_CNTL as u32 | 1 << 31
    RTC_CNTL_CLK_CONF = RTC_CNTL_CLK_CONF as u32 & ~(1 << 16 | 1 << 26 | 1 << 28)
    RTC_CNTL_SDIO_CONF = RTC_CNTL_SDIO_CONF as u32 & ~(1 << 22) | 1 << 21
    // rtc_sleep_low_init for a deep sleep: TIMER1's waits at their defaults
    // (soc/rtc.h: pll_buf_wait 20, bits 24..31; xtl_buf_wait 100, 14..23;
    // ck8m_wait 20, 6..13)
    RTC_CNTL_TIMER1 = RTC_CNTL_TIMER1 as u32 & 0x3F | (20 << 24 | 100 << 14 | 20 << 6)
    // rtc_deep_sleep_start: the wake enables, no rejection (the whole
    // register 0), the wake and reject flags cleared, sleep_en; then the
    // wait for the reject or wake flag
    RTC_CNTL_WAKEUP_STATE.wakeup_ena = ena
    RTC_CNTL_SLP_REJECT_CONF = 0
    RTC_CNTL_INT_CLR_RTC = 3
    RTC_CNTL_STATE0.sleep_en = 1
    while RTC_CNTL_INT_RAW_RTC.slp_wakeup_int_raw == 0 && RTC_CNTL_INT_RAW_RTC.slp_reject_int_raw == 0 {}
    RTC_CNTL_OPTIONS0 = 1 << 31   // RESET: rtc_cntl_ll_reset_system's sw_sys_rst
    loop {}
}

// What ended the deep sleep this boot wakes from: None after any other
// reset (WAKE_RESET), else the source by SLP_WAKEUP_CAUSE.
pub fn wake_source() -> Option<Wake> {
    if RTC_CNTL_RESET_STATE.reset_cause_procpu != 5 { return None }
    let c = RTC_CNTL_SLP_WAKEUP_CAUSE.wakeup_cause as u32
    if c & WAKE_TIMER != 0 { return Some(RTC_CORE) }
    if c & WAKE_GPIO != 0 { return Some(GPIO) }
    None
}

// The C3 has one core: there is no other core to wake.
pub fn core_wake(target: Wake) {}
