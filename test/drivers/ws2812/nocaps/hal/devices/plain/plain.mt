// mote: check
// A made-up part for err_caps.mt (docs/drivers.md §9.2): the ATtiny85's
// manifest under another name, with exact_timing false in its CAPS, so its
// capability set has neither programs nor exact-timing (docs/deps.md §7).
// It checks clean on its own.
// ATtiny85 (also ATtiny25/45 with smaller memories), from the Atmel
// datasheet 2586. Hand-written for Phase 1 and small on purpose: the
// memory map, the vectors, the pin interrupts, the pins, and the
// registers Phase 1 uses.
//
// Register addresses are data addresses (the I/O address plus 0x20), so
// one number serves lds/sts, in/out and sbi/cbi; DEVICE.io says which of
// them reach a register. Fields are listed from bit 0 up; _ is reserved
// space, written as 0.

use hal.device.{Timer8Fast, Arch, Caps, Device, Edge, Enable, ExtInt, Io, Memory, PinChange, Pin, Pull, Sense, Sleep, System, Timer8, Usi, Wake}

pub const DEVICE: Device = Device {
    name: "plain",
    arch: Arch.Avr25,
    osc: 8.mhz(),
    clock: 1.mhz(),                    // CKDIV8 is programmed at the factory
    signature: [0x1E, 0x93, 0x0B],
    flash: Memory { start: 0x0000, size: 8192, page: 64 },
    sram: Memory { start: 0x0060, size: 512, page: 0 },
    eeprom: Memory { start: 0x0000, size: 512, page: 4 },
    io: Io { base: 0x20, bit_end: 0x40, end: 0x60 },
    reserved: 2,
}

pub const VECTORS: [Str; 15] = [
    "RESET",
    "INT0",
    "PCINT0",
    "TIMER1_COMPA",
    "TIMER1_OVF",
    "TIMER0_OVF",
    "EE_RDY",
    "ANA_COMP",
    "ADC",
    "TIMER1_COMPB",
    "TIMER0_COMPA",
    "TIMER0_COMPB",
    "WDT",
    "USI_START",
    "USI_OVF",
]

// ---- pins ------------------------------------------------------------------

pub const PB0: Pin = Pin { port: b'B', bit: 0 }
pub const PB1: Pin = Pin { port: b'B', bit: 1 }
pub const PB2: Pin = Pin { port: b'B', bit: 2 }
pub const PB3: Pin = Pin { port: b'B', bit: 3 }
pub const PB4: Pin = Pin { port: b'B', bit: 4 }
pub const PB5: Pin = Pin { port: b'B', bit: 5 }    // RESET unless RSTDISBL is programmed

// INT0 senses a low level or any edge (MCUCR.isc0); a pin change
// interrupt fires on any change of a pin enabled in PCMSK, so it cannot
// be asked for one edge.
pub const INTERRUPTS: [ExtInt; 2] = [
    ExtInt {
        vector: "INT0",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [PB2],
    },
    ExtInt {
        vector: "PCINT0",
        sense: Sense { low: false, change: true, falling: false, rising: false },
        pins: [PB0, PB1, PB2, PB3, PB4, PB5],
    },
]

// The names a program uses for the facts above (docs/manifest.md §9):
// what an input can be pulled to, what a pin interrupt can be asked to
// sense, and the interrupts that wake the part. `pcint.enable(btn, edge =
// falling)` is refused here because PCINT0 senses only `change`.
pub const pullup: Pull = Pull.Up
pub const low: Edge = Edge.Low
pub const change: Edge = Edge.Change
pub const falling: Edge = Edge.Falling
pub const rising: Edge = Edge.Rising
pub const INT0: Wake = Wake { vector: 1 }
pub const PCINT0: Wake = Wake { vector: 2 }
pub const TIMER1_COMPA: Wake = Wake { vector: 3 }
pub const TIMER1_OVF: Wake = Wake { vector: 4 }
pub const TIMER0_OVF: Wake = Wake { vector: 5 }
pub const EE_RDY: Wake = Wake { vector: 6 }
pub const ANA_COMP: Wake = Wake { vector: 7 }
pub const ADC: Wake = Wake { vector: 8 }
pub const TIMER1_COMPB: Wake = Wake { vector: 9 }
pub const TIMER0_COMPA: Wake = Wake { vector: 10 }
pub const TIMER0_COMPB: Wake = Wake { vector: 11 }
pub const WDT: Wake = Wake { vector: 12 }
pub const USI_START: Wake = Wake { vector: 13 }
pub const USI_OVF: Wake = Wake { vector: 14 }

// The sleep modes, in the order of MCUCR.sm (datasheet 7.1): Timer0 and
// INT0's edges stop in AdcNoise and PowerDown, which only a low level on
// INT0, a pin change or the watchdog wake; power-down also stops the
// system clock and takes 6 cycles to start again.
pub enum Mode { Idle, AdcNoise, PowerDown }

// What wakes the part from each mode (datasheet 7.1, table 7-1): idle
// keeps every clock but the CPU's, so any interrupt; ADC noise reduction
// INT0 (its low level only), a pin change, the USI start condition, the
// ADC, the watchdog and EEPROM ready (SPM ready has no vector here);
// power-down INT0 (its low level only), a pin change, the USI start
// condition and the watchdog. power.sleep's wake_on is checked against it.
pub const SLEEP: [Sleep; 3] = [
    Sleep {
        mode: "Idle",
        wake_on: [INT0, PCINT0, TIMER1_COMPA, TIMER1_OVF, TIMER0_OVF, EE_RDY, ANA_COMP, ADC,
            TIMER1_COMPB, TIMER0_COMPA, TIMER0_COMPB, WDT, USI_START, USI_OVF],
    },
    Sleep { mode: "AdcNoise", wake_on: [INT0, PCINT0, EE_RDY, ADC, WDT, USI_START] },
    Sleep { mode: "PowerDown", wake_on: [INT0, PCINT0, WDT, USI_START] },
]

// ---- ports -------------------------------------------------------------------

// Writing a 1 to a PINB bit toggles the PORTB bit (datasheet 10.2.2).
pub reg PINB @0x36 : bits(u8) { pinb0..pinb5: 1, _: 2 } access w1t
pub reg DDRB @0x37 : bits(u8) { ddb0..ddb5: 1, _: 2 }
pub reg PORTB @0x38 : bits(u8) { pb0..pb5: 1, _: 2 }

// ---- timer/counter 0 -----------------------------------------------------------

pub reg TCCR0A @0x4A : bits(u8) { wgm0: 2, _: 2, com0b: 2, com0a: 2 }
// FOC0A and FOC0B are strobes: they read as 0.
pub reg TCCR0B @0x53 : bits(u8) { cs0: 3, wgm02: 1, _: 2, foc0b: 1, foc0a: 1 } access { foc0b: wo, foc0a: wo }
pub reg TCNT0 @0x52 : u8
pub reg OCR0A @0x49 : u8
pub reg OCR0B @0x48 : u8

// Shared with timer 1.
pub reg TIMSK @0x59 : bits(u8) { _: 1, toie0: 1, toie1: 1, ocie0b: 1, ocie0a: 1, ocie1b: 1, ocie1a: 1, _: 1 }
pub reg TIFR @0x58 : bits(u8) { _: 1, tov0: 1, tov1: 1, ocf0b: 1, ocf0a: 1, ocf1b: 1, ocf1a: 1, _: 1 } access w1c
// Timer/Counter1 (datasheet §12): 8 bits on its own prescaler; cs1 the
// clock divided by 2^(cs1 - 1) (0 stopped), ctc1 clears it after OCR1C;
// com1a and pwm1a drive OC1A, which the cpu engine leaves alone. PLLCSR's
// pcke would clock it from the PLL (64 MHz), which it does not use.
pub reg TCCR1 @0x50 : bits(u8) { cs1: 4, com1a: 2, pwm1a: 1, ctc1: 1 }
pub reg TCNT1 @0x4F : u8
pub reg OCR1A @0x4E : u8
pub reg OCR1B @0x4B : u8
pub reg OCR1C @0x4D : u8
pub reg PLLCSR @0x47 : bits(u8) { plock: 1, plle: 1, pcke: 1, _: 4, lsm: 1 } access { plock: ro }
// PSR0 and PSR1 clear themselves once the prescaler is reset; FOC1A and
// FOC1B are strobes.
pub reg GTCCR @0x4C : bits(u8) { psr0: 1, psr1: 1, foc1a: 1, foc1b: 1, com1b: 2, pwm1b: 1, tsm: 1 } access { foc1a: wo, foc1b: wo }

// ---- system --------------------------------------------------------------------

// isc0: INT0 sense (0 low level, 1 any change, 2 falling, 3 rising);
// sm: sleep mode (0 idle, 1 ADC noise reduction, 2 power-down).
pub reg MCUCR @0x55 : bits(u8) { isc0: 2, bodse: 1, sm: 2, se: 1, pud: 1, bods: 1 }
// Reset flags, cleared by writing 0.
pub reg MCUSR @0x54 : bits(u8) { porf: 1, extrf: 1, borf: 1, wdrf: 1, _: 4 }
pub reg GIMSK @0x5B : bits(u8) { _: 5, pcie: 1, int0: 1, _: 1 }
pub reg GIFR @0x5A : bits(u8) { _: 5, pcif: 1, intf0: 1, _: 1 } access w1c
pub reg PCMSK @0x35 : bits(u8) { pcint0..pcint5: 1, _: 2 }
// Three bytes of I/O space with no function of their own, which sbi, cbi,
// sbis and sbic reach. The micro executor keeps its ready mask and its
// event bits there (docs/exec.md §3).
pub reg GPIOR0 @0x31 : bits(u8) { b0..b7: 1 }
pub reg GPIOR1 @0x32 : bits(u8) { b0..b7: 1 }
pub reg GPIOR2 @0x33 : bits(u8) { b0..b7: 1 }
pub reg WDTCR @0x41 : bits(u8) { wdp: 3, wde: 1, wdce: 1, wdp3: 1, wdie: 1, wdif: 1 } access { wdif: w1c }

// ---- what enables each interrupt ---------------------------------------------

// The registers of the peripherals Phase 1 has no driver for, declared for
// their interrupt enables (datasheet 17.7.1, 16.2.2, 5.5.3): EEPE and ADSC
// clear themselves, ACI and ADIF are cleared by writing a one.
pub reg EECR @0x3C : bits(u8) { eere: 1, eepe: 1, eempe: 1, eerie: 1, eepm: 2, _: 2 }
pub reg ACSR @0x28 : bits(u8) { acis: 2, _: 1, acie: 1, aci: 1, aco: 1, acbg: 1, acd: 1 } access { aci: w1c, aco: ro }
pub reg ADCSRA @0x26 : bits(u8) { adps: 3, adie: 1, adif: 1, adate: 1, adsc: 1, aden: 1 } access { adif: w1c }

// The field that turns on each vector's interrupt (docs/manifest.md §12).
pub const ENABLES: [Enable; 14] = [
    Enable { vector: "INT0", reg: "GIMSK", field: "int0" },
    Enable { vector: "PCINT0", reg: "GIMSK", field: "pcie" },
    Enable { vector: "TIMER1_COMPA", reg: "TIMSK", field: "ocie1a" },
    Enable { vector: "TIMER1_OVF", reg: "TIMSK", field: "toie1" },
    Enable { vector: "TIMER0_OVF", reg: "TIMSK", field: "toie0" },
    Enable { vector: "EE_RDY", reg: "EECR", field: "eerie" },
    Enable { vector: "ANA_COMP", reg: "ACSR", field: "acie" },
    Enable { vector: "ADC", reg: "ADCSRA", field: "adie" },
    Enable { vector: "TIMER1_COMPB", reg: "TIMSK", field: "ocie1b" },
    Enable { vector: "TIMER0_COMPA", reg: "TIMSK", field: "ocie0a" },
    Enable { vector: "TIMER0_COMPB", reg: "TIMSK", field: "ocie0b" },
    Enable { vector: "WDT", reg: "WDTCR", field: "wdie" },
    Enable { vector: "USI_START", reg: "USICR", field: "usisie" },
    Enable { vector: "USI_OVF", reg: "USICR", field: "usioie" },
]

// ---- the tick ------------------------------------------------------------------

// [std] tick (docs/exec.md §14.4), configured from mote.toml as DEVICE.clock
// is (0: not given): Timer0's prescaler makes the tick, 256 of its counts,
// 256 × TICK_PRESCALER cycles; 64 when no tick is asked for. The compiler
// accepts only a tick the prescaler can make (8, 64, 256 or 1024).
pub const STD_TICK_US: u32 = 0
pub const TICK_PRESCALER: u32 = if STD_TICK_US == 0 { 64 } else { (STD_TICK_US as u64 * (DEVICE.clock / 1.hz()) as u64 / 256_000_000) as u32 }

// Timer0's clock select for TICK_PRESCALER (cs0: 2 is /8, 3 /64, 4 /256, 5 /1024).
pub const TICK_CS: u8 = if TICK_PRESCALER == 8 { 2 } else if TICK_PRESCALER == 256 { 4 } else if TICK_PRESCALER == 1024 { 5 } else { 3 }

// doc.pdf: the micro executor has "u16 ticks from one 8-bit timer overflow
// ISR", and an executor's hardware timer comes "from the manifest". Here
// it is Timer0 at clock / 64 with its overflow interrupt (hal.timer.tick's
// TICK is 256 × 64 cycles). .block() on timer.after, where no executor
// runs, calls this before its loop (docs/exec.md §3.3); the executor writes
// the same registers whole at reset (docs/exec.md §3).
pub fn tick_start() {
    TCCR0B = TICK_CS            // cs0: clock / TICK_PRESCALER (64 by default)
    TIMSK.toie0 = 1
}

// ---- what the micro executor and hal.pcint need of the part --------------------

// The executor's set-up (docs/exec.md §3), which runs first after the
// startup, so these registers hold their reset value, 0, and are written
// whole: with the tick (a task can wait for time), Timer0 at clock / 64
// with its overflow interrupt; and sleep enabled in `mode` (idle with the
// tick, Timer0 runs there; else power-down).
pub fn exec_tick() {
    TCCR0B = TICK_CS            // cs0: clock / TICK_PRESCALER (64 by default)
    TIMSK = 0x02                // toie0
}
pub fn exec_sleep(mode: Mode) { MCUCR = 0x20 | (mode as u8) << 3 }   // se, and sm (bits 3, 4)

// hal.pcint's: the pins of `mask` (port B) raise PCINT0, or no longer do.
pub fn pcint_on(mask: u8) {
    PCMSK = PCMSK | mask
    GIMSK.pcie = 1
}
pub fn pcint_off(mask: u8) { PCMSK = PCMSK & ~mask }

// ---- the cpu engine's timer --------------------------------------------------

// The cpu engine's isr mode (docs/program.md §17.11) runs a program's
// steps from Timer1's compare A (state slot 0) or B (slot 1), the timer in
// normal mode at clk/64 (cs1 = 7), so a tick is 64 core cycles, 8 µs at 8
// MHz, and its 8 bits wrap every 2 ms: a step further off goes in chunks
// (docs/program.md §17.11.5). The micro executor's Timer0 is left alone.
// CPU_TIMER_COUNT is TCNT1's address, which a routine reads at a region's
// start.
pub const CPU_TIMER_HZ: u32 = (DEVICE.clock / 1.hz()) as u32 / 64
pub const CPU_TIMER_COUNT: u32 = 0x4F
pub const CPU_TIMER_BITS: u32 = 8

#[isr_safe]
pub fn cpu_timer_now() -> u32 { TCNT1 as u32 }

// Compare A at at's low 8 bits: its flag cleared and its interrupt on;
// whether the count is past it already (the match then comes a wrap
// later, so the caller runs the step at once).
#[isr_safe]
pub fn cpu_timer_set0(at: u32) -> bool {
    OCR1A = at as u8
    TIFR = 0x40
    ((at as u8 -% TCNT1) as i8) < 2
}

#[isr_safe]
pub fn cpu_timer_set1(at: u32) -> bool {
    OCR1B = at as u8
    TIFR = 0x20
    ((at as u8 -% TCNT1) as i8) < 2
}

// Compare A's (B's) interrupt on, the timer started if it was not.
#[isr_safe]
pub fn cpu_timer_on0() {
    timer1_on()
    TIMSK.ocie1a = 1
}
#[isr_safe]
pub fn cpu_timer_on1() {
    timer1_on()
    TIMSK.ocie1b = 1
}

// Timer1 running at clk/64, and sleep (when the executor enabled it) in
// idle, the deepest mode whose clock counts Timer1: the executors choose
// power-down when no task waits for time (docs/exec.md §3).
#[isr_safe]
fn timer1_on() {
    if TCCR1.cs1 == 0 {
        TCCR1 = 7
    }
    if MCUCR.se == 1 {
        MCUCR.sm = 0
    }
}

// The compare's flag is cleared by its interrupt's entry: nothing to do.
#[isr_safe]
pub fn cpu_timer_ack0() {}
#[isr_safe]
pub fn cpu_timer_ack1() {}

#[isr_safe]
pub fn cpu_timer_off0() { TIMSK.ocie1a = 0 }
#[isr_safe]
pub fn cpu_timer_off1() { TIMSK.ocie1b = 0 }

// ---- universal serial interface -----------------------------------------------

pub reg USIDR @0x2F : u8
// The buffer holds what USIDR held at the last counter overflow.
pub reg USIBR @0x30 : u8 access ro
pub reg USISR @0x2E : bits(u8) { usicnt: 4, usidc: 1, usipf: 1, usioif: 1, usisif: 1 } access { usidc: ro, usipf: w1c, usioif: w1c, usisif: w1c }
// USICLK and USITC are strobes: they read as 0.
pub reg USICR @0x2D : bits(u8) { usitc: 1, usiclk: 1, usics: 2, usiwm: 2, usioie: 1, usisie: 1 } access { usitc: wo, usiclk: wo }

// ---- the registers by what they do (docs/manifest.md §14) ----------------------

pub const SYSTEM: System = System {
    reset_flags: "MCUSR",
    watchdog: "WDTCR",
    sleep: "MCUCR",
    pull_ups: "MCUCR",
    int_sense: "MCUCR",
}

pub const TIMER0: Timer8 = Timer8 {
    control_a: "TCCR0A",
    control_b: "TCCR0B",
    count: "TCNT0",
    compare_a: "OCR0A",
    compare_b: "OCR0B",
    prescaler: "GTCCR",
    overflow: "TIMER0_OVF",
    match_a: "TIMER0_COMPA",
    match_b: "TIMER0_COMPB",
}

// Timer/Counter1, 8 bits on its own prescaler: the cpu engine's isr mode
// runs its programs from compare A and B (docs/program.md §17.11).
pub const TIMER1: Timer8Fast = Timer8Fast {
    control: "TCCR1",
    count: "TCNT1",
    compare_a: "OCR1A",
    compare_b: "OCR1B",
    top: "OCR1C",
    overflow: "TIMER1_OVF",
    match_a: "TIMER1_COMPA",
    match_b: "TIMER1_COMPB",
}

// The USI and its two-wire pins (datasheet 15.3.4: SDA is PB0, DI; SCL is
// PB2, USCK).
pub const USI: Usi = Usi {
    data: "USIDR",
    buffer: "USIBR",
    status: "USISR",
    control: "USICR",
    sda: PB0,
    scl: PB2,
}

pub const PIN_CHANGES: [PinChange; 1] = [PinChange { vector: "PCINT0", mask: "PCMSK" }]

// The field each vector's pending interrupt sets (its flag; FLAGS lists
// the ones the simulator models).
pub const FLAGS: [Enable; 9] = [
    Enable { vector: "INT0", reg: "GIFR", field: "intf0" },
    Enable { vector: "PCINT0", reg: "GIFR", field: "pcif" },
    Enable { vector: "TIMER0_OVF", reg: "TIFR", field: "tov0" },
    Enable { vector: "TIMER0_COMPA", reg: "TIFR", field: "ocf0a" },
    Enable { vector: "TIMER0_COMPB", reg: "TIFR", field: "ocf0b" },
    Enable { vector: "TIMER1_OVF", reg: "TIFR", field: "tov1" },
    Enable { vector: "TIMER1_COMPA", reg: "TIFR", field: "ocf1a" },
    Enable { vector: "TIMER1_COMPB", reg: "TIFR", field: "ocf1b" },
    Enable { vector: "WDT", reg: "WDTCR", field: "wdif" },
]

// ---- the capability set ------------------------------------------------------

// The capability set (docs/manifest.md §17): 512 bytes of RAM, so no data
// stacks, and 8 KB of flash, which doc.pdf's table does not count as room
// for the soft f32 routines ("ATmega328 and up"); the core runs from its
// flash with no cache, so cycle counts are exact. Tier 0.
pub const CAPS: Caps = Caps {
    softfloat: false,
    softfloat64: false,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: false,
    dma: false,
    cores: 1,
    programs: "",
    radio: false,
    usb: false,
}
