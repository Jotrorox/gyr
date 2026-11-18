// ESP32-C6 (an ESP32-C6-DevKitC-1: an HP core, RV32IMAC at 160 MHz with
// 512 KB of SRAM, and an LP core, RV32IMAC with 16 KB of LP SRAM, which
// runs while the HP core sleeps; 4 MB of flash behind the cache, Wi-Fi 6,
// BLE 5 and 802.15.4), from the ESP32-C6 Technical Reference Manual and
// ESP-IDF v5.2.1's soc/ headers (soc.h, interrupts.h, reg_base.h,
// io_mux_reg.h, plic_reg.h, interrupt_matrix_reg.h). Its registers are
// regs.mt, generated from Espressif's SVD (docs/manifest.md §24.7); this
// file states the part's facts by what they do, the two cores each on
// its own (CORES, docs/manifest.md §25). No board of this part has run a
// Mote image yet: what could not be read in a header is marked.
// Addresses are bus addresses.

use hal.cpu
use hal.device.{Arch, Block, Caps, Core, CoreVector, Device, Edge, Exec, ExtInt, Io, IrqMatrix, LoadedCore, Memory, Param, Pin, PowerMode, Pull, Region, Reset, Riscv, Sense, Sleep, Wake, WakeReset}

// clock: the HP core's, what clock_init() configures (the PLL's 160 MHz
// undivided). osc: the 40 MHz crystal. flash: the DevKitC's 4 MB through
// the cache's window; sram: the HP SRAM. io: from the PLIC at 0x20001000
// to the end of the peripherals.
pub const DEVICE: Device = Device {
    name: "esp32c6",
    arch: Arch.Rv32,
    osc: 40.mhz(),
    clock: 160.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x42000000, size: 4 * 1024 * 1024, page: 4096 },
    sram: Memory { start: 0x40800000, size: 512 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x20000000, bit_end: 0x20000000, end: 0x600D0000 },
    reserved: 0,
}

// The HAL's files for this part are the ESP family's (docs/manifest.md §19).
pub const FAMILY: Str = "esp"

// The capability set (docs/manifest.md §17), the HP core's: tier 2. The
// LP core is compiled under the preset its section states (CORES).
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: true,
    dma: true,
    cores: 2,
    programs: "rmt",
    radio: true,
    usb: false,
}
pub const RADIO: [Str; 3] = ["wifi", "ble", "802.15.4"]
// The part's accelerators (SHA, AES, RSA, the RNG, ECC, HMAC and the
// digital signature) are no ACCEL yet: ACCEL names the engine module of
// each accelerated trait (docs/manifest.md §27, docs/accel.md §2), and the
// engines are docs/accel.md §10's follow-up.

// The core the image starts on, the HP core (docs/manifest.md §24): its
// 77 interrupt sources are mapped to 31 CPU lines as on the ESP32-C3, the
// map in the interrupt matrix and the lines' controls in the PLIC
// (IRQ_MATRIX). boot and stack as on the C3 (soc.h's SOC_ROM_STACK_START).
// timing: the C3's table stands in for this core's, which Espressif does
// not publish either (a guess until a board measures it).
pub const RISCV: Riscv = Riscv {
    isa: "rv32imac",
    atomics: "native",
    irqc: "c3",
    lines: 31,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x4087E610,
    timing: "c3",
}

// How the HP system resets itself (docs/manifest.md §24.4): LP_AON_SYS_CFG's
// hpsys_sw_reset, which ESP-IDF's esp_rom_software_reset_system() writes.
pub const RESET: Reset = Reset { reg: 0x600B1034, value: 0x80000000 }

// The interrupt matrix by what its registers do (docs/manifest.md §24.3):
// the map registers are INTMTX's (interrupt_matrix_reg.h), the lines'
// controls PLIC MX's (plic_reg.h: PLIC_MXINT_ENABLE, _TYPE, _CLEAR,
// PLIC_MXINT0_PRI, PLIC_MXINT_THRESH).
pub const IRQ_MATRIX: IrqMatrix = IrqMatrix {
    map: 0x60010000,
    enable: 0x20001000,
    kind: 0x20001004,
    clear: 0x20001008,
    priority: 0x20001010,
    threshold: 0x20001090,
}

// The two cores (docs/manifest.md §25; doc.pdf's `core hp { ... }` and
// `core lp { ... }`). The HP core starts at reset and reaches everything;
// the LP core reaches the LP SRAM alone, where the HP core copies its
// image before the PMU starts it, and is compiled under the Tier 0 preset
// with the micro executor. Its clock is the crystal's half, 20 MHz
// (doc.pdf's figure; the LP core can also run from the 17.5 MHz RC
// oscillator), its vector table at the start of the LP SRAM and its reset
// entry 0x80 above it (ESP-IDF's lp_core linker script, as recalled; task
// 59 had no TRM to check them against: a board run decides,
// LOADED_CORES). The LP peripherals are the LP core's.
pub const CORES: [Core; 2] = [
    Core {
        name: "hp",
        isa: "rv32imac",
        atomics: "native",
        clock: 160.mhz(),
        ram: "hp_sram",
        code: "flash",
        reaches: ["flash", "hp_sram", "lp_sram"],
        vectors: 0,
        boot: "reset",
        via: "",
        tier: 2,
        exec: Exec.Full,
        peripherals: [],
    },
    Core {
        name: "lp",
        isa: "rv32imac",
        atomics: "native",
        clock: 20.mhz(),
        ram: "lp_sram",
        code: "lp_sram",
        reaches: ["lp_sram"],
        vectors: 0x50000000,
        boot: "loaded_by(hp)",
        via: "PMU",
        tier: 0,
        exec: Exec.Micro,
        peripherals: ["LP_TIMER", "LP_UART", "LP_I2C0", "LP_IO"],
    },
]

// The region both cores reach, where a `shared` static may live
// (docs/cores.md §3).
pub const SHARED: [Str; 1] = ["lp_sram"]

// What the LP core needs beyond its section (docs/manifest.md §25.1,
// docs/cores.md §11): it starts 0x80 above its vectors, at its image's
// startup (ESP-IDF's lp_core linker script: the vector table at the start
// of the LP SRAM, the reset 0x80 above it); its peripherals' interrupts
// are ORed into its interrupt 30 (ESP-IDF's lp_core_interrupts.c:
// MIE_ALL_INTS_MASK), and LPPERI's INTERRUPT_SOURCE says which ask, bit 0
// LP_IO (no source of VECTORS), 1 LP_I2C, 2 LP_UART, 3 LP_TIMER, 4 the
// modem's, 5 PMU (lpperi_reg.h's order, as recalled: neither the bits nor
// the register's offset, 0x20, has been checked against the TRM or a
// board).
pub const LOADED_CORES: [LoadedCore; 1] = [
    LoadedCore { name: "lp", entry: 0x50000080, line: 30, status: 0x600B2820, sources: ["", "LP_I2C", "LP_UART", "LP_TIMER", "", "PMU"] },
]

// core.NAME (docs/cores.md §11): core.lp in a wake_on list and in
// power.wake_cause() is the LP core's request, which reaches the HP core
// through the PMU (its wake source PMU); core.hp names the HP core for
// power.wake(core.hp) on the LP core and wakes nothing itself.
pub const CORE_LP: Wake = Wake { vector: 14 }
pub const CORE_HP: Wake = Wake { vector: 0 }

// The line of which each core has its own (docs/manifest.md §23): the
// executors' tick, SYSTIMER's comparator 0 on the HP core, the LP timer's
// target 1 on the LP core (the hooks below choose by cpu.core_number()).
pub const CORE_VECTORS: [CoreVector; 1] = [
    CoreVector { vector: "SYSTIMER_TARGET0", core1: "LP_TIMER" },
]

// How the startup tells a wake from deep sleep (docs/power.md §3):
// LP_CLKRST_RESET_CAUSE's reset_cause is 5, a core's deep sleep (ESP-IDF's
// soc/reset_reasons.h for the C6), after a deep sleep and at no other boot.
pub const WAKE_RESET: WakeReset = WakeReset { reg: 0x600B0410, mask: 0x1F, value: 5 }

// The reset, then the interrupt sources by number (ESP-IDF's
// soc/interrupts.h, ETS_*_INTR_SOURCE, without the prefix and suffix).
pub const VECTORS: [Str; 78] = [
    "RESET",
    "WIFI_MAC",
    "WIFI_MAC_NMI",
    "WIFI_PWR",
    "WIFI_BB",
    "BT_MAC",
    "BT_BB",
    "BT_BB_NMI",
    "LP_TIMER",
    "COEX",
    "BLE_TIMER",
    "BLE_SEC",
    "I2C_MASTER",
    "ZB_MAC",
    "PMU",
    "EFUSE",
    "LP_RTC_TIMER",
    "LP_UART",
    "LP_I2C",
    "LP_WDT",
    "LP_PERI_TIMEOUT",
    "LP_APM_M0",
    "LP_APM_M1",
    "FROM_CPU_INTR0",
    "FROM_CPU_INTR1",
    "FROM_CPU_INTR2",
    "FROM_CPU_INTR3",
    "ASSIST_DEBUG",
    "TRACE",
    "CACHE",
    "CPU_PERI_TIMEOUT",
    "GPIO",
    "GPIO_NMI",
    "PAU",
    "HP_PERI_TIMEOUT",
    "MODEM_PERI_TIMEOUT",
    "HP_APM_M0",
    "HP_APM_M1",
    "HP_APM_M2",
    "HP_APM_M3",
    "LP_APM0",
    "MSPI",
    "I2S1",
    "UHCI0",
    "UART0",
    "UART1",
    "LEDC",
    "TWAI0",
    "TWAI1",
    "USB_SERIAL_JTAG",
    "RMT",
    "I2C_EXT0",
    "TG0_T0_LEVEL",
    "TG0_T1_LEVEL",
    "TG0_WDT_LEVEL",
    "TG1_T0_LEVEL",
    "TG1_T1_LEVEL",
    "TG1_WDT_LEVEL",
    "SYSTIMER_TARGET0",
    "SYSTIMER_TARGET1",
    "SYSTIMER_TARGET2",
    "APB_ADC",
    "MCPWM0",
    "PCNT",
    "PARL_IO",
    "SLC0",
    "SLC",
    "DMA_IN_CH0",
    "DMA_IN_CH1",
    "DMA_IN_CH2",
    "DMA_OUT_CH0",
    "DMA_OUT_CH1",
    "DMA_OUT_CH2",
    "GSPI2",
    "AES",
    "SHA",
    "RSA",
    "ECC",
]

// The memory map as the second-stage bootloader leaves it (TRM "System
// and Memory"; soc.h). The flash is one window for code and data, an
// image byte at file offset X at flash + X; a miss costs what it does on
// the C3 (the model's figure). The HP SRAM is one region on both buses;
// the LP SRAM is the 16 KB both cores reach and deep sleep keeps. The
// mask ROM at 0x40000000 is left out.
pub const MEMORY: [Region; 3] = [
    Region { name: "hp_sram", start: 0x40800000, size: 512 * 1024, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "flash", start: 0x42000000, size: 4 * 1024 * 1024, access: "rx", cost: 1, wait: 0, miss: 168, line: 32 },
    Region { name: "lp_sram", start: 0x50000000, size: 16 * 1024, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
]

// The peripheral blocks by what they are (docs/sim_esp.md §11, §14). The GPIO,
// the IO MUX, SYSTIMER and the USB-Serial-JTAG are the C3's models (the
// GPIO matrix's input selectors are 6 bits wide here: `insel`); the
// interrupt matrix has the map alone (`layout 1`) and plicmx the lines;
// an IO MUX register resets to 0x800 here, its input off and no pull.
// espregs keeps what is written: the clock and reset block, the PMU, the
// watchdogs. The LP blocks are task 59's (docs/sim_esp.md §15): the PMU
// (c6pmu: sleep, wake, the LP core's start at `entry`; `lpcore` and
// `lptimer` the wake enables' bits of the LP core's request and the LP
// timer, as recalled from ESP-IDF's pmu_reg.h), LP_CLKRST's reset cause,
// the LP timer on RC_SLOW, LPPERI's interrupt status, the LP pins (owned
// by the LP side where LP_AON_GPIO_MUX at `mux` says so) and the LP I2C
// master (espi2c on its own pins, LP_GPIO6 SDA and LP_GPIO7 SCL: `pins` is
// (1 + SCL) << 8 | (1 + SDA), its clock XTAL_D2's 20 MHz); `kept` marks the
// blocks that keep running while the HP core sleeps. LP_UART has no model.
pub const BLOCKS: [Block; 20] = [
    Block { model: "plicmx", name: "PLIC_MX", base: 0x20001000, size: 0x100, cost: 1, wait: 0, params: [] },
    Block { model: "espuart", name: "UART0", base: 0x60000000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 43 }, Param { key: "rxrst", value: 22 }, Param { key: "sclk", value: 80_000_000 }, Param { key: "update", value: 0x98 }] },
    Block { model: "espi2c", name: "I2C0", base: 0x60004000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 50 }, Param { key: "scl", value: 45 }, Param { key: "sda", value: 46 }, Param { key: "hz", value: 40_000_000 }] },
    Block { model: "espregs", name: "TIMG0", base: 0x60008000, size: 0x100, cost: 1, wait: 0, params: [] },
    Block { model: "espregs", name: "TIMG1", base: 0x60009000, size: 0x100, cost: 1, wait: 0, params: [] },
    Block { model: "systimer", name: "SYSTIMER", base: 0x6000A000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 57 }, Param { key: "hz", value: 16_000_000 }] },
    Block { model: "usbjtag", name: "USB_DEVICE", base: 0x6000F000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "irq", value: 48 }] },
    Block { model: "intmatrix", name: "INTMTX", base: 0x60010000, size: 0x800, cost: 1, wait: 0, params: [Param { key: "layout", value: 1 }] },
    Block { model: "espiomux", name: "IO_MUX", base: 0x60090000, size: 0x100, cost: 1, wait: 0, params: [Param { key: "gpio0", value: 0x0800FF0F }, Param { key: "txd", value: 16 }, Param { key: "rxd", value: 17 }, Param { key: "reset", value: 0x800 }] },
    Block { model: "espgpio", name: "GPIO", base: 0x60091000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 30 }, Param { key: "pins", value: 31 }, Param { key: "insel", value: 6 }] },
    Block { model: "espregs", name: "PCR", base: 0x60096000, size: 0x1000, cost: 1, wait: 0, params: [] },
    Block { model: "c6pmu", name: "PMU", base: 0x600B0000, size: 0x400, cost: 1, wait: 0, params: [Param { key: "entry", value: 0x50000080 }, Param { key: "lpcore", value: 11 }, Param { key: "lptimer", value: 4 }, Param { key: "kept", value: 1 }] },
    Block { model: "lpclkrst", name: "LP_CLKRST", base: 0x600B0400, size: 0x400, cost: 1, wait: 0, params: [Param { key: "kept", value: 1 }] },
    Block { model: "lptimer", name: "LP_TIMER", base: 0x600B0C00, size: 0x400, cost: 1, wait: 0, params: [Param { key: "irq", value: 7 }, Param { key: "hz", value: 136_000 }, Param { key: "kept", value: 1 }] },
    Block { model: "lpuart", name: "LP_UART", base: 0x600B1400, size: 0x400, cost: 1, wait: 0, params: [Param { key: "irq", value: 16 }] },
    Block { model: "espi2c", name: "LP_I2C0", base: 0x600B1800, size: 0x400, cost: 1, wait: 0, params: [Param { key: "irq", value: 17 }, Param { key: "pins", value: 0x0807 }, Param { key: "hz", value: 20_000_000 }, Param { key: "kept", value: 1 }] },
    Block { model: "espregs", name: "LP_AON", base: 0x600B1000, size: 0x400, cost: 1, wait: 0, params: [Param { key: "reset", value: 0x34 }, Param { key: "reset_mask", value: 0x80000000 }, Param { key: "kept", value: 1 }] },
    Block { model: "espregs", name: "LP_WDT", base: 0x600B1C00, size: 0x400, cost: 1, wait: 0, params: [Param { key: "kept", value: 1 }] },
    Block { model: "lpio", name: "LP_IO", base: 0x600B2000, size: 0x400, cost: 1, wait: 0, params: [Param { key: "mux", value: 0x600B1028 }, Param { key: "kept", value: 1 }] },
    Block { model: "lpperi", name: "LPPERI", base: 0x600B2800, size: 0x400, cost: 1, wait: 0, params: [Param { key: "status", value: 0x20 }, Param { key: "kept", value: 1 }] },
]

// GPIO0..GPIO30. On the DevKitC-1 GPIO8 is the RGB LED's data line, GPIO9
// the BOOT button, GPIO12 and GPIO13 the USB-Serial-JTAG's D- and D+,
// GPIO16 and GPIO17 UART0's TX and RX, GPIO24..GPIO30 the flash; GPIO0..
// GPIO7 are also the LP pins LP_GPIO0..7.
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
pub const GPIO22: Pin = Pin { port: b'0', bit: 22 }
pub const GPIO23: Pin = Pin { port: b'0', bit: 23 }
pub const GPIO24: Pin = Pin { port: b'0', bit: 24 }
pub const GPIO25: Pin = Pin { port: b'0', bit: 25 }
pub const GPIO26: Pin = Pin { port: b'0', bit: 26 }
pub const GPIO27: Pin = Pin { port: b'0', bit: 27 }
pub const GPIO28: Pin = Pin { port: b'0', bit: 28 }
pub const GPIO29: Pin = Pin { port: b'0', bit: 29 }
pub const GPIO30: Pin = Pin { port: b'0', bit: 30 }

// Every GPIO interrupts on the one source GPIO, at a level or an edge.
pub const INTERRUPTS: [ExtInt; 1] = [
    ExtInt {
        vector: "GPIO",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [GPIO0, GPIO1, GPIO2, GPIO3, GPIO4, GPIO5, GPIO6, GPIO7, GPIO8, GPIO9, GPIO10,
            GPIO11, GPIO12, GPIO13, GPIO14, GPIO15, GPIO16, GPIO17, GPIO18, GPIO19, GPIO20,
            GPIO21, GPIO22, GPIO23, GPIO24, GPIO25, GPIO26, GPIO27, GPIO28, GPIO29, GPIO30],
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
pub const LP_TIMER: Wake = Wake { vector: 8 }
pub const COEX: Wake = Wake { vector: 9 }
pub const BLE_TIMER: Wake = Wake { vector: 10 }
pub const BLE_SEC: Wake = Wake { vector: 11 }
pub const I2C_MASTER: Wake = Wake { vector: 12 }
pub const ZB_MAC: Wake = Wake { vector: 13 }
pub const PMU: Wake = Wake { vector: 14 }
pub const EFUSE: Wake = Wake { vector: 15 }
pub const LP_RTC_TIMER: Wake = Wake { vector: 16 }
pub const LP_UART: Wake = Wake { vector: 17 }
pub const LP_I2C: Wake = Wake { vector: 18 }
pub const LP_WDT: Wake = Wake { vector: 19 }
pub const LP_PERI_TIMEOUT: Wake = Wake { vector: 20 }
pub const LP_APM_M0: Wake = Wake { vector: 21 }
pub const LP_APM_M1: Wake = Wake { vector: 22 }
pub const FROM_CPU_INTR0: Wake = Wake { vector: 23 }
pub const FROM_CPU_INTR1: Wake = Wake { vector: 24 }
pub const FROM_CPU_INTR2: Wake = Wake { vector: 25 }
pub const FROM_CPU_INTR3: Wake = Wake { vector: 26 }
pub const ASSIST_DEBUG: Wake = Wake { vector: 27 }
pub const TRACE: Wake = Wake { vector: 28 }
pub const CACHE: Wake = Wake { vector: 29 }
pub const CPU_PERI_TIMEOUT: Wake = Wake { vector: 30 }
pub const GPIO: Wake = Wake { vector: 31 }
pub const GPIO_NMI: Wake = Wake { vector: 32 }
pub const PAU: Wake = Wake { vector: 33 }
pub const HP_PERI_TIMEOUT: Wake = Wake { vector: 34 }
pub const MODEM_PERI_TIMEOUT: Wake = Wake { vector: 35 }
pub const HP_APM_M0: Wake = Wake { vector: 36 }
pub const HP_APM_M1: Wake = Wake { vector: 37 }
pub const HP_APM_M2: Wake = Wake { vector: 38 }
pub const HP_APM_M3: Wake = Wake { vector: 39 }
pub const LP_APM0: Wake = Wake { vector: 40 }
pub const MSPI: Wake = Wake { vector: 41 }
pub const I2S1: Wake = Wake { vector: 42 }
pub const UHCI0: Wake = Wake { vector: 43 }
pub const UART0: Wake = Wake { vector: 44 }
pub const UART1: Wake = Wake { vector: 45 }
pub const LEDC: Wake = Wake { vector: 46 }
pub const TWAI0: Wake = Wake { vector: 47 }
pub const TWAI1: Wake = Wake { vector: 48 }
pub const USB_SERIAL_JTAG: Wake = Wake { vector: 49 }
pub const RMT: Wake = Wake { vector: 50 }
pub const I2C_EXT0: Wake = Wake { vector: 51 }
pub const TG0_T0_LEVEL: Wake = Wake { vector: 52 }
pub const TG0_T1_LEVEL: Wake = Wake { vector: 53 }
pub const TG0_WDT_LEVEL: Wake = Wake { vector: 54 }
pub const TG1_T0_LEVEL: Wake = Wake { vector: 55 }
pub const TG1_T1_LEVEL: Wake = Wake { vector: 56 }
pub const TG1_WDT_LEVEL: Wake = Wake { vector: 57 }
pub const SYSTIMER_TARGET0: Wake = Wake { vector: 58 }
pub const SYSTIMER_TARGET1: Wake = Wake { vector: 59 }
pub const SYSTIMER_TARGET2: Wake = Wake { vector: 60 }
pub const APB_ADC: Wake = Wake { vector: 61 }
pub const MCPWM0: Wake = Wake { vector: 62 }
pub const PCNT: Wake = Wake { vector: 63 }
pub const PARL_IO: Wake = Wake { vector: 64 }
pub const SLC0: Wake = Wake { vector: 65 }
pub const SLC: Wake = Wake { vector: 66 }
pub const DMA_IN_CH0: Wake = Wake { vector: 67 }
pub const DMA_IN_CH1: Wake = Wake { vector: 68 }
pub const DMA_IN_CH2: Wake = Wake { vector: 69 }
pub const DMA_OUT_CH0: Wake = Wake { vector: 70 }
pub const DMA_OUT_CH1: Wake = Wake { vector: 71 }
pub const DMA_OUT_CH2: Wake = Wake { vector: 72 }
pub const GSPI2: Wake = Wake { vector: 73 }
pub const AES: Wake = Wake { vector: 74 }
pub const SHA: Wake = Wake { vector: 75 }
pub const RSA: Wake = Wake { vector: 76 }
pub const ECC: Wake = Wake { vector: 77 }

// The sleep modes (docs/manifest.md §10, §26; doc.pdf's `mode DeepSleep {
// keeps [lp_sram], reset_on_wake, wake_on [core.lp, lp_gpio, lp_timer] }`).
// Idle is wfi. LightSleep keeps both memories and goes on. DeepSleep
// powers the HP core and its SRAM down: lp_sram alone keeps its bytes and
// waking is a reset; what wakes it reaches the HP core through the PMU
// (the LP core's request, an LP pin) or is the LP timer. A Wake names an
// interrupt source below 64: Idle lists those.
pub enum Mode { Idle, LightSleep, DeepSleep }

pub const SLEEP: [Sleep; 3] = [
    Sleep {
        mode: "Idle",
        wake_on: [WIFI_MAC, WIFI_MAC_NMI, WIFI_PWR, WIFI_BB, BT_MAC, BT_BB, BT_BB_NMI, LP_TIMER, COEX,
            BLE_TIMER, BLE_SEC, I2C_MASTER, ZB_MAC, PMU, EFUSE, LP_RTC_TIMER, LP_UART, LP_I2C,
            LP_WDT, LP_PERI_TIMEOUT, LP_APM_M0, LP_APM_M1, FROM_CPU_INTR0, FROM_CPU_INTR1,
            FROM_CPU_INTR2, FROM_CPU_INTR3, ASSIST_DEBUG, TRACE, CACHE, CPU_PERI_TIMEOUT, GPIO,
            GPIO_NMI, PAU, HP_PERI_TIMEOUT, MODEM_PERI_TIMEOUT, HP_APM_M0, HP_APM_M1, HP_APM_M2,
            HP_APM_M3, LP_APM0, MSPI, I2S1, UHCI0, UART0, UART1, LEDC, TWAI0, TWAI1,
            USB_SERIAL_JTAG, RMT, I2C_EXT0, TG0_T0_LEVEL, TG0_T1_LEVEL, TG0_WDT_LEVEL,
            TG1_T0_LEVEL, TG1_T1_LEVEL, TG1_WDT_LEVEL, SYSTIMER_TARGET0, SYSTIMER_TARGET1,
            SYSTIMER_TARGET2, APB_ADC, MCPWM0, PCNT],
    },
    Sleep { mode: "LightSleep", wake_on: [PMU, LP_RTC_TIMER, GPIO, UART0] },
    Sleep { mode: "DeepSleep", wake_on: [PMU, LP_RTC_TIMER] },
]
pub const POWER: [PowerMode; 2] = [
    PowerMode { mode: "LightSleep", keeps: ["hp_sram", "lp_sram"], reset_on_wake: false },
    PowerMode { mode: "DeepSleep", keeps: ["lp_sram"], reset_on_wake: true },
]

// The default console (docs/manifest.md §24.8).
pub const CONSOLE: Str = "usb-serial-jtag"

// ---- the clock, the watchdogs ----------------------------------------------------

// What the startup calls before main: the second-stage bootloader left
// the HP core on the PLL at 80 MHz (the 160 MHz divided by 2) with the LP
// watchdog running; this turns the watchdogs off and takes the divider to
// 1. The keys are ESP-IDF's, as on the C3, as recalled; nothing here has
// run on a board.
pub fn clock_init() {
    LP_WDT_WDTWPROTECT = 0x50D83AA1
    LP_WDT_WDTCONFIG0 = 0
    LP_WDT_WDTWPROTECT = 0
    LP_WDT_SWD_WPROTECT = 0x8F1D312A
    LP_WDT_SWD_CONF.swd_auto_feed_en = 1
    LP_WDT_SWD_WPROTECT = 0
    TIMG0_WDTWPROTECT = 0x50D83AA1
    TIMG0_WDTCONFIG0 = 0
    TIMG0_WDTWPROTECT = 0
    PCR_CPU_FREQ_CONF.cpu_hs_div_num = if DEVICE.clock / 1.hz() == 160_000_000 { 0 } else { 1 }
    PCR_SYSCLK_CONF.soc_clk_sel = 1
}

// ---- what the executors and the HAL find here (docs/manifest.md §14) ---------------

// The LP core's clock for its executor (docs/cores.md §11): the LP timer
// counts RC_SLOW, 136 kHz nominal (uncalibrated: a board's is within a few
// per cent), 48 bits from power-on, through every sleep; its target 1 is
// the LP core's (the LP side's interrupt main_timer_lp_int), target 0 the
// HP core's wake from deep sleep. A count is read by latching it into
// MAIN_BUF0.
pub const LP_SLOW_HZ: u64 = 136_000

fn lp_count() -> u64 {
    LP_TIMER_UPDATE = 1 << 28
    (LP_TIMER_MAIN_BUF0_HIGH.main_timer_buf0_high as u64) << 32 | LP_TIMER_MAIN_BUF0_LOW as u64
}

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
    PCR_SYSTIMER_CONF.systimer_clk_en = 1
    PCR_SYSTIMER_CONF.systimer_rst_en = 0
    SYSTIMER_CONF.clk_en = 1
    SYSTIMER_INT_CLR = 1
    SYSTIMER_INT_ENA.target0_int_ena = 1
}

// [std] tick (docs/exec.md §14.4): the tick in microseconds, 0 when
// mote.toml gives none.
pub const STD_TICK_US: u32 = 0

// The micro executor's tick (docs/manifest.md §14): on the HP core
// comparator 0 every EXEC_TICK_US, in the comparator's period mode, so it
// does not drift; on the LP core the LP timer's target 1, each tick's
// target the last one's plus a tick's counts.
pub const EXEC_TICK_US: u32 = if STD_TICK_US == 0 { 1000 } else { STD_TICK_US }
const LP_TICK: u64 = EXEC_TICK_US as u64 * LP_SLOW_HZ / 1_000_000

pub fn exec_tick() {
    if cpu.core_number() == 1 {
        let at = lp_count() + LP_TICK
        LP_TIMER_LP_INT_CLR = 1 << 31
        LP_TIMER_LP_INT_ENA = 1 << 31
        LP_TIMER_TAR1_LOW = at as u32
        LP_TIMER_TAR1_HIGH = (at >> 32) as u32 & 0xFFFF | 1 << 31
    } else {
        systimer_on()
        SYSTIMER_TARGET0_CONF = 1 << 30 | EXEC_TICK_US * 16
        SYSTIMER_COMP0_LOAD = 1
        SYSTIMER_CONF.target0_work_en = 1
    }
}

pub fn tick_start() {
    if !tick_armed() { exec_tick() }
}

#[isr_safe]
pub fn exec_tick_ack() {
    if cpu.core_number() == 1 {
        LP_TIMER_LP_INT_CLR = 1 << 31
        let at = ((LP_TIMER_TAR1_HIGH.main_timer_tar_high1 as u64) << 32 | LP_TIMER_TAR1_LOW as u64) + LP_TICK
        LP_TIMER_TAR1_LOW = at as u32
        LP_TIMER_TAR1_HIGH = (at >> 32) as u32 & 0xFFFF | 1 << 31
    } else {
        SYSTIMER_INT_CLR = 1
    }
}

pub fn tick_us() -> u32 {
    if cpu.core_number() == 1 { (lp_count() * 1_000_000 / LP_SLOW_HZ) as u32 } else { (systimer_ticks() >> 4) as u32 }
}

pub fn tick_armed() -> bool {
    if cpu.core_number() == 1 { LP_TIMER_LP_INT_ENA == 1 << 31 } else { SYSTIMER_INT_ENA.target0_int_ena == 1 }
}

// The full executor's clock (docs/exec.md §14.4): the count in
// microseconds (its low word), and the alarm that wakes it when the count
// reaches `at`: comparator 0 on the HP core, the LP timer's target 1 on
// the LP core.
pub fn exec_clock() {
    if cpu.core_number() == 1 { LP_TIMER_LP_INT_ENA = 1 << 31 } else { systimer_on() }
}

pub fn exec_now() -> u32 { tick_us() }

pub fn exec_alarm(at: u32) {
    if cpu.core_number() == 1 {
        let now = lp_count()
        let ahead = at -% (now * 1_000_000 / LP_SLOW_HZ) as u32
        let t = now + ahead as u64 * LP_SLOW_HZ / 1_000_000 + 1
        LP_TIMER_TAR1_LOW = t as u32
        LP_TIMER_TAR1_HIGH = (t >> 32) as u32 & 0xFFFF | 1 << 31
    } else {
        let now = systimer_ticks()
        let ahead = at -% (now >> 4) as u32
        systimer_target0(now + ahead as u64 * 16)
    }
}

#[isr_safe]
pub fn exec_alarm_ack() {
    if cpu.core_number() == 1 { LP_TIMER_LP_INT_CLR = 1 << 31 } else { SYSTIMER_INT_CLR = 1 }
}

// ---- UART0's and I2C0's clocks and signals (hal.uart's and hal.i2c's esp files) ----

// The C6 keeps its peripherals' clocks in PCR (the C6 TRM's "Reset and
// Clock"; ESP-IDF's uart_ll.h and i2c_ll.h): UART0 clocked and out of
// reset, its source clock PLL_F80M (uart0_sclk_sel 1), undivided, so
// CLKDIV divides 80 MHz as on the C3; the UART's own CLK_CONF only enables
// its transmitter's and receiver's clocks.
pub const UART0_SCLK_HZ: u32 = 80_000_000

pub fn uart0_clock() {
    PCR_UART0_CONF = 1               // uart0_clk_en, out of reset
    PCR_UART0_SCLK_CONF = 1 << 22 | 1 << 20   // uart0_sclk_en, uart0_sclk_sel 1 (PLL_F80M), div 0
    UART0_CLK_CONF = 1 << 25 | 1 << 24        // rx_sclk_en, tx_sclk_en
}

// The C6's UART takes its configuration into its core clock's domain when
// REG_UPDATE is written, and clears it when that is done.
pub fn uart0_update() {
    UART0_REG_UPDATE = 1
    while UART0_REG_UPDATE.reg_update == 1 {}
}

// A signal's input from pin `bit` through the matrix (FUNCn_IN_SEL_CFG's
// sel is bit 7, in_sel bits 0..5 on the C6).
pub const IN_SEL_ON: u32 = 1 << 7

// I2C0 clocked and out of reset in PCR, its source clock the 40 MHz
// crystal (i2c_sclk_sel 0), undivided.
pub fn i2c0_clock() {
    PCR_I2C0_CONF = 1                // i2c0_clk_en, out of reset
    PCR_I2C_SCLK_CONF = 1 << 22      // i2c_sclk_en; i2c_sclk_sel 0, the crystal, undivided
    I2C0_CLK_CONF = 1 << 21          // sclk_active
}

// I2CEXT0_SCL and I2CEXT0_SDA in the C6's GPIO matrix (gpio_sig_map.h).
pub const I2C0_SCL_SIGNAL: u32 = 45
pub const I2C0_SDA_SIGNAL: u32 = 46

pub fn i2c0_inputs(sda: u8, scl: u8) {
    GPIO_FUNC46_IN_SEL_CFG = IN_SEL_ON | sda as u32
    GPIO_FUNC45_IN_SEL_CFG = IN_SEL_ON | scl as u32
}

// ---- deep sleep, its wake and the LP core (hal.power's esp file, docs/power.md, docs/cores.md §11) ----

// The PMU's wake enables and causes (SLP_WAKEUP_CNTL2, STATUS0; ESP-IDF's
// pmu_reg.h for the C6 as recalled, unchecked against the TRM): the LP
// timer 4, the LP core's request 11. The model's (BLOCKS: PMU's lptimer
// and lpcore) are the same numbers.
const WAKE_LP_TIMER: u32 = 1 << 4
const WAKE_LP_CORE: u32 = 1 << 11

// The timer wake `d` from now: the LP timer's target 0.
pub fn rtc_alarm(d: Duration) {
    let at = lp_count() + d / 1.us() * LP_SLOW_HZ / 1_000_000
    LP_TIMER_TAR0_LOW = at as u32
    LP_TIMER_TAR0_HIGH = (at >> 32) as u32 & 0xFFFF | 1 << 31
}

// The timer wake one `period` after the last alarm (hal.power's
// wake_every): target 0's registers are the LP timer's, which a deep
// sleep's reset of the HP system leaves as they were; when that alarm is
// not at least a millisecond ahead (a cold boot, or a period missed), one
// period from now.
pub fn rtc_alarm_every(period: Duration) {
    let step = period / 1.us() * LP_SLOW_HZ / 1_000_000
    let now = lp_count()
    var at = (LP_TIMER_TAR0_HIGH.main_timer_tar_high0 as u64) << 32 | LP_TIMER_TAR0_LOW as u64
    at = at + step
    if at <= now + LP_SLOW_HZ / 1000 { at = now + step }
    LP_TIMER_TAR0_LOW = at as u32
    LP_TIMER_TAR0_HIGH = (at >> 32) as u32 & 0xFFFF | 1 << 31
}

// Deep sleep (ESP-IDF's pmu_sleep_start, as far as a deep sleep needs it):
// the wake enables of wake_on, no rejection, then sleep_req. The HP
// system's power domains are left as the PMU's reset has them (the model
// does not read them). The part wakes through a reset of the HP system;
// the LP core and lp_sram go on.
pub fn deep_sleep(wake_on: [Wake; ..8]) -> never {
    var ena: u32 = 0
    for w in wake_on {
        if w.vector == LP_RTC_TIMER.vector { ena = ena | WAKE_LP_TIMER }
        if w.vector == CORE_LP.vector { ena = ena | WAKE_LP_CORE }
    }
    PMU_SLP_WAKEUP_CNTL2 = ena
    PMU_SLP_WAKEUP_CNTL1 = 0
    PMU_SLP_WAKEUP_CNTL0 = 1 << 31
    loop {}
}

// What ended the deep sleep this boot wakes from: None after any other
// reset (WAKE_RESET), else core.lp for the LP core's request, LP_RTC_TIMER
// for the LP timer.
pub fn wake_source() -> Option<Wake> {
    if LP_CLKRST_RESET_CAUSE.reset_cause != 5 { return None }
    let c = PMU_SLP_WAKEUP_STATUS0
    if c & WAKE_LP_CORE != 0 { return Some(CORE_LP) }
    if c & WAKE_LP_TIMER != 0 { return Some(LP_RTC_TIMER) }
    None
}

// power.wake(core.hp) on the LP core: the PMU's lp_trigger_hp (ESP-IDF's
// ulp_lp_core_wakeup_main_processor). On the HP core it starts nothing: an
// LP core it has started runs until the part is reset.
pub fn core_wake(target: Wake) {
    if cpu.core_number() == 1 && target.vector == CORE_HP.vector { PMU_HP_LP_CPU_COMM = 1 << 30 }
}

// core.lp.start() (docs/cores.md §11), once the compiler's core_load has
// copied the LP core's image to the LP SRAM: the LP core enabled
// (LP_AON_LPCORE's disable cleared), its wake source the HP core's
// trigger (PMU_LP_CPU_PWR1's lp_cpu_wakeup_en, bit 0 as recalled), then
// hp_trigger_lp, which starts it at LOADED_CORES' entry (ESP-IDF's
// ulp_lp_core_run).
pub fn core_start() {
    LP_AON_LPCORE.disable = 0
    PMU_LP_CPU_PWR1 = 1
    PMU_HP_LP_CPU_COMM = 1 << 31
}
