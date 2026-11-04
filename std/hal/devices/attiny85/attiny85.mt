// ATtiny85 (also ATtiny25/45 with smaller memories), from the Atmel
// datasheet 2586. Hand-written for Phase 1 and small on purpose: the
// memory map, the vectors, the pin interrupts, the pins, and the
// registers Phase 1 uses.
//
// Register addresses are data addresses (the I/O address plus 0x20), so
// one number serves lds/sts, in/out and sbi/cbi; DEVICE.io says which of
// them reach a register. Fields are listed from bit 0 up; _ is reserved
// space, written as 0.

use hal.device.{Arch, Device, Edge, Enable, ExtInt, Io, Memory, Pin, Pull, Sense, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "attiny85",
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

// doc.pdf: the micro executor has "u16 ticks from one 8-bit timer overflow
// ISR", and an executor's hardware timer comes "from the manifest". Here
// it is Timer0 at clock / 64 with its overflow interrupt (hal.timer.tick's
// TICK is 256 × 64 cycles). .block() on timer.after, where no executor
// runs, calls this before its loop (docs/exec.md §3.3); the executor writes
// the same registers whole at reset (docs/exec.md §3).
pub fn tick_start() {
    TCCR0B = 3                  // cs0: clock / 64
    TIMSK.toie0 = 1
}

// ---- universal serial interface -----------------------------------------------

pub reg USIDR @0x2F : u8
// The buffer holds what USIDR held at the last counter overflow.
pub reg USIBR @0x30 : u8 access ro
pub reg USISR @0x2E : bits(u8) { usicnt: 4, usidc: 1, usipf: 1, usioif: 1, usisif: 1 } access { usidc: ro, usipf: w1c, usioif: w1c, usisif: w1c }
// USICLK and USITC are strobes: they read as 0.
pub reg USICR @0x2D : bits(u8) { usitc: 1, usiclk: 1, usics: 2, usiwm: 2, usioie: 1, usisie: 1 } access { usitc: wo, usiclk: wo }
