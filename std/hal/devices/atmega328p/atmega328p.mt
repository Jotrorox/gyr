// ATmega328P (the Arduino Uno's part), from the Atmel datasheet 7810.
// Written the same way as hal.devices.attiny85: the memory map, the
// vectors, the pin interrupts, the pins, and the registers of the ports,
// timers 0 and 1, the external and pin change interrupts, sleep, the
// watchdog, and the serial blocks (USART0, SPI, TWI).
//
// Register addresses are data addresses. Registers at 0x60 and above are
// extended I/O: only lds and sts reach them, which DEVICE.io states.
// Fields are listed from bit 0 up; _ is reserved space, written as 0.

use hal.device.{Arch, Caps, Device, Edge, Enable, Exec, ExtInt, Io, Memory, PinChange, Pin, Pull, Sense, Sleep, System, Timer8, Timer16, Usart, Wake}

pub const DEVICE: Device = Device {
    name: "atmega328p",
    arch: Arch.Avr5,
    osc: 8.mhz(),
    clock: 1.mhz(),                    // CKDIV8 is programmed at the factory
    signature: [0x1E, 0x95, 0x0F],
    flash: Memory { start: 0x0000, size: 32768, page: 128 },
    sram: Memory { start: 0x0100, size: 2048, page: 0 },
    eeprom: Memory { start: 0x0000, size: 1024, page: 4 },
    io: Io { base: 0x20, bit_end: 0x40, end: 0x60 },
    reserved: 2,
}

pub const VECTORS: [Str; 26] = [
    "RESET",
    "INT0",
    "INT1",
    "PCINT0",
    "PCINT1",
    "PCINT2",
    "WDT",
    "TIMER2_COMPA",
    "TIMER2_COMPB",
    "TIMER2_OVF",
    "TIMER1_CAPT",
    "TIMER1_COMPA",
    "TIMER1_COMPB",
    "TIMER1_OVF",
    "TIMER0_COMPA",
    "TIMER0_COMPB",
    "TIMER0_OVF",
    "SPI_STC",
    "USART_RX",
    "USART_UDRE",
    "USART_TX",
    "ADC",
    "EE_READY",
    "ANALOG_COMP",
    "TWI",
    "SPM_READY",
]

// ---- pins ------------------------------------------------------------------

pub const PB0: Pin = Pin { port: b'B', bit: 0 }
pub const PB1: Pin = Pin { port: b'B', bit: 1 }
pub const PB2: Pin = Pin { port: b'B', bit: 2 }
pub const PB3: Pin = Pin { port: b'B', bit: 3 }
pub const PB4: Pin = Pin { port: b'B', bit: 4 }
pub const PB5: Pin = Pin { port: b'B', bit: 5 }
pub const PB6: Pin = Pin { port: b'B', bit: 6 }    // XTAL1 with an external crystal
pub const PB7: Pin = Pin { port: b'B', bit: 7 }    // XTAL2 with an external crystal

pub const PC0: Pin = Pin { port: b'C', bit: 0 }
pub const PC1: Pin = Pin { port: b'C', bit: 1 }
pub const PC2: Pin = Pin { port: b'C', bit: 2 }
pub const PC3: Pin = Pin { port: b'C', bit: 3 }
pub const PC4: Pin = Pin { port: b'C', bit: 4 }
pub const PC5: Pin = Pin { port: b'C', bit: 5 }
pub const PC6: Pin = Pin { port: b'C', bit: 6 }    // RESET unless RSTDISBL is programmed

pub const PD0: Pin = Pin { port: b'D', bit: 0 }
pub const PD1: Pin = Pin { port: b'D', bit: 1 }
pub const PD2: Pin = Pin { port: b'D', bit: 2 }
pub const PD3: Pin = Pin { port: b'D', bit: 3 }
pub const PD4: Pin = Pin { port: b'D', bit: 4 }
pub const PD5: Pin = Pin { port: b'D', bit: 5 }
pub const PD6: Pin = Pin { port: b'D', bit: 6 }
pub const PD7: Pin = Pin { port: b'D', bit: 7 }

// INT0 and INT1 sense a low level or any edge (EICRA); the pin change
// interrupts fire on any change of a pin enabled in their PCMSKn.
pub const INTERRUPTS: [ExtInt; 5] = [
    ExtInt {
        vector: "INT0",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [PD2],
    },
    ExtInt {
        vector: "INT1",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [PD3],
    },
    ExtInt {
        vector: "PCINT0",
        sense: Sense { low: false, change: true, falling: false, rising: false },
        pins: [PB0, PB1, PB2, PB3, PB4, PB5, PB6, PB7],
    },
    ExtInt {
        vector: "PCINT1",
        sense: Sense { low: false, change: true, falling: false, rising: false },
        pins: [PC0, PC1, PC2, PC3, PC4, PC5, PC6],
    },
    ExtInt {
        vector: "PCINT2",
        sense: Sense { low: false, change: true, falling: false, rising: false },
        pins: [PD0, PD1, PD2, PD3, PD4, PD5, PD6, PD7],
    },
]

// The names a program uses for the facts above (docs/manifest.md §9), as
// the ATtiny85's manifest gives them: what an input can be pulled to, the
// senses of the pin interrupts, and the wake sources, after their vectors.
pub const pullup: Pull = Pull.Up
pub const low: Edge = Edge.Low
pub const change: Edge = Edge.Change
pub const falling: Edge = Edge.Falling
pub const rising: Edge = Edge.Rising
pub const INT0: Wake = Wake { vector: 1 }
pub const INT1: Wake = Wake { vector: 2 }
pub const PCINT0: Wake = Wake { vector: 3 }
pub const PCINT1: Wake = Wake { vector: 4 }
pub const PCINT2: Wake = Wake { vector: 5 }
pub const WDT: Wake = Wake { vector: 6 }
pub const TIMER2_COMPA: Wake = Wake { vector: 7 }
pub const TIMER2_COMPB: Wake = Wake { vector: 8 }
pub const TIMER2_OVF: Wake = Wake { vector: 9 }
pub const TIMER1_CAPT: Wake = Wake { vector: 10 }
pub const TIMER1_COMPA: Wake = Wake { vector: 11 }
pub const TIMER1_COMPB: Wake = Wake { vector: 12 }
pub const TIMER1_OVF: Wake = Wake { vector: 13 }
pub const TIMER0_COMPA: Wake = Wake { vector: 14 }
pub const TIMER0_COMPB: Wake = Wake { vector: 15 }
pub const TIMER0_OVF: Wake = Wake { vector: 16 }
pub const SPI_STC: Wake = Wake { vector: 17 }
pub const USART_RX: Wake = Wake { vector: 18 }
pub const USART_UDRE: Wake = Wake { vector: 19 }
pub const USART_TX: Wake = Wake { vector: 20 }
pub const ADC: Wake = Wake { vector: 21 }
pub const EE_READY: Wake = Wake { vector: 22 }
pub const ANALOG_COMP: Wake = Wake { vector: 23 }
pub const TWI: Wake = Wake { vector: 24 }
pub const SPM_READY: Wake = Wake { vector: 25 }

// The sleep modes, by the value of SMCR.sm (datasheet 10.11.1).
pub enum Mode { Idle = 0, AdcNoise = 1, PowerDown = 2, PowerSave = 3, Standby = 6, ExtendedStandby = 7 }

// What wakes the part from each mode (datasheet 10.1, table 10-1): idle
// any interrupt; ADC noise reduction INT0/INT1 (their low level only), the
// pin changes, the TWI address match, Timer2 (on its asynchronous clock),
// SPM and EEPROM ready, the ADC and the watchdog; power-down and standby
// INT0/INT1 (low level), the pin changes, the TWI address match and the
// watchdog; power-save and extended standby those and Timer2.
pub const SLEEP: [Sleep; 6] = [
    Sleep {
        mode: "Idle",
        wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TIMER2_COMPA, TIMER2_COMPB, TIMER2_OVF,
            TIMER1_CAPT, TIMER1_COMPA, TIMER1_COMPB, TIMER1_OVF, TIMER0_COMPA, TIMER0_COMPB,
            TIMER0_OVF, SPI_STC, USART_RX, USART_UDRE, USART_TX, ADC, EE_READY, ANALOG_COMP,
            TWI, SPM_READY],
    },
    Sleep {
        mode: "AdcNoise",
        wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TIMER2_COMPA, TIMER2_COMPB, TIMER2_OVF,
            ADC, EE_READY, TWI, SPM_READY],
    },
    Sleep { mode: "PowerDown", wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TWI] },
    Sleep {
        mode: "PowerSave",
        wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TIMER2_COMPA, TIMER2_COMPB, TIMER2_OVF, TWI],
    },
    Sleep { mode: "Standby", wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TWI] },
    Sleep {
        mode: "ExtendedStandby",
        wake_on: [INT0, INT1, PCINT0, PCINT1, PCINT2, WDT, TIMER2_COMPA, TIMER2_COMPB, TIMER2_OVF, TWI],
    },
]

// ---- ports -------------------------------------------------------------------

// Writing a 1 to a PINx bit toggles the PORTx bit (datasheet 13.2.2).
pub reg PINB @0x23 : bits(u8) { pinb0..pinb7: 1 } access w1t
pub reg DDRB @0x24 : bits(u8) { ddb0..ddb7: 1 }
pub reg PORTB @0x25 : bits(u8) { pb0..pb7: 1 }
pub reg PINC @0x26 : bits(u8) { pinc0..pinc6: 1, _: 1 } access w1t
pub reg DDRC @0x27 : bits(u8) { ddc0..ddc6: 1, _: 1 }
pub reg PORTC @0x28 : bits(u8) { pc0..pc6: 1, _: 1 }
pub reg PIND @0x29 : bits(u8) { pind0..pind7: 1 } access w1t
pub reg DDRD @0x2A : bits(u8) { ddd0..ddd7: 1 }
pub reg PORTD @0x2B : bits(u8) { pd0..pd7: 1 }

// ---- timer/counter 0 -----------------------------------------------------------

pub reg TCCR0A @0x44 : bits(u8) { wgm0: 2, _: 2, com0b: 2, com0a: 2 }
// FOC0A and FOC0B are strobes: they read as 0.
pub reg TCCR0B @0x45 : bits(u8) { cs0: 3, wgm02: 1, _: 2, foc0b: 1, foc0a: 1 } access { foc0b: wo, foc0a: wo }
pub reg TCNT0 @0x46 : u8
pub reg OCR0A @0x47 : u8
pub reg OCR0B @0x48 : u8
pub reg TIMSK0 @0x6E : bits(u8) { toie0: 1, ocie0a: 1, ocie0b: 1, _: 5 }
pub reg TIFR0 @0x35 : bits(u8) { tov0: 1, ocf0a: 1, ocf0b: 1, _: 5 } access w1c

// [std] tick (docs/exec.md §14.4), configured from mote.toml as DEVICE.clock
// is (0: not given): Timer0's prescaler makes the tick, 256 of its counts,
// 256 × TICK_PRESCALER cycles; 64 when no tick is asked for. The compiler
// accepts only a tick the prescaler can make (8, 64, 256 or 1024).
pub const STD_TICK_US: u32 = 0
pub const TICK_PRESCALER: u32 = if STD_TICK_US == 0 { 64 } else { (STD_TICK_US as u64 * (DEVICE.clock / 1.hz()) as u64 / 256_000_000) as u32 }

// Timer0's clock select for TICK_PRESCALER (cs0: 2 is /8, 3 /64, 4 /256, 5 /1024).
pub const TICK_CS: u8 = if TICK_PRESCALER == 8 { 2 } else if TICK_PRESCALER == 256 { 4 } else if TICK_PRESCALER == 1024 { 5 } else { 3 }

// The tick (doc.pdf: an executor's hardware timer comes "from the
// manifest"): Timer0 at clock / 64 with its overflow interrupt, as on the
// ATtiny85. .block() on timer.after calls this before its loop
// (docs/exec.md §3.3).
pub fn tick_start() {
    TCCR0B = TICK_CS            // cs0: clock / TICK_PRESCALER (64 by default)
    TIMSK0.toie0 = 1
}

// The micro executor's set-up (docs/exec.md §3), as on the ATtiny85 with
// this part's names: Timer0 at clock / 64 with its overflow interrupt,
// and sleep enabled in `mode` (SMCR: se in bit 0, sm in bits 1-3).
// Written whole: they hold their reset value, 0.
pub fn exec_tick() {
    TCCR0B = TICK_CS            // cs0: clock / TICK_PRESCALER (64 by default)
    TIMSK0 = 0x01               // toie0
}
pub fn exec_sleep(mode: Mode) { SMCR = 0x01 | (mode as u8) << 1 }

// ---- timer/counter 1 (16-bit) ----------------------------------------------------

pub reg TCCR1A @0x80 : bits(u8) { wgm1: 2, _: 2, com1b: 2, com1a: 2 }
pub reg TCCR1B @0x81 : bits(u8) { cs1: 3, wgm12: 1, wgm13: 1, _: 1, ices1: 1, icnc1: 1 }
// FOC1A and FOC1B are strobes: they read as 0.
pub reg TCCR1C @0x82 : bits(u8) { _: 6, foc1b: 1, foc1a: 1 } access { foc1b: wo, foc1a: wo }
pub reg TCNT1 @0x84 : u16
pub reg ICR1 @0x86 : u16
pub reg OCR1A @0x88 : u16
pub reg OCR1B @0x8A : u16
pub reg TIMSK1 @0x6F : bits(u8) { toie1: 1, ocie1a: 1, ocie1b: 1, _: 2, icie1: 1, _: 2 }
pub reg TIFR1 @0x36 : bits(u8) { tov1: 1, ocf1a: 1, ocf1b: 1, _: 2, icf1: 1, _: 2 } access w1c

// Shared by the timers' prescalers.
pub reg GTCCR @0x43 : bits(u8) { psrsync: 1, psrasy: 1, _: 5, tsm: 1 }

// The cpu engine's isr mode (docs/program.md §17.11) runs a program's
// steps from Timer1's compare A (state slot 0) or B (slot 1), the timer in
// normal mode at clk/1, so a tick is a core cycle; the micro executor's
// Timer0 is left alone. CPU_TIMER_COUNT is TCNT1's address (its low byte,
// read first), which a routine reads at a region's start.
pub const CPU_TIMER_HZ: u32 = (DEVICE.clock / 1.hz()) as u32
pub const CPU_TIMER_COUNT: u32 = 0x84
pub const CPU_TIMER_BITS: u32 = 16

#[isr_safe]
pub fn cpu_timer_now() -> u32 { TCNT1 as u32 }

// Compare A at at's low 16 bits: its flag cleared and its interrupt on,
// the timer started if it was not; whether the count is past it already
// (the match then comes a wrap later, so the caller runs the step at once).
#[isr_safe]
pub fn cpu_timer_set0(at: u32) -> bool {
    OCR1A = at as u16
    TIFR1 = 0x02
    ((at as u16 -% TCNT1) as i16) < 2
}

#[isr_safe]
pub fn cpu_timer_set1(at: u32) -> bool {
    OCR1B = at as u16
    TIFR1 = 0x04
    ((at as u16 -% TCNT1) as i16) < 2
}

// Compare A's (B's) interrupt on, the timer started if it was not: before
// the first compare of a program that can go on (cpu_timer_set does not).
#[isr_safe]
pub fn cpu_timer_on0() {
    timer1_on()
    TIMSK1.ocie1a = 1
}
#[isr_safe]
pub fn cpu_timer_on1() {
    timer1_on()
    TIMSK1.ocie1b = 1
}

// Timer1 running, and sleep (when the executor enabled it) in idle, the
// deepest mode whose clkIO counts Timer1: the executors choose power-down
// when no task waits for time (docs/exec.md §3).
#[isr_safe]
fn timer1_on() {
    if TCCR1B.cs1 == 0 {
        TCCR1B = 1
    }
    if SMCR.se == 1 {
        SMCR.sm = 0
    }
}

// The compare's flag is cleared by its interrupt's entry: nothing to do.
#[isr_safe]
pub fn cpu_timer_ack0() {}
#[isr_safe]
pub fn cpu_timer_ack1() {}

#[isr_safe]
pub fn cpu_timer_off0() { TIMSK1.ocie1a = 0 }
#[isr_safe]
pub fn cpu_timer_off1() { TIMSK1.ocie1b = 0 }

// ---- external and pin change interrupts --------------------------------------

// isc0, isc1: INT0 and INT1 sense (0 low level, 1 any change, 2 falling,
// 3 rising).
pub reg EICRA @0x69 : bits(u8) { isc0: 2, isc1: 2, _: 4 }
pub reg EIMSK @0x3D : bits(u8) { int0: 1, int1: 1, _: 6 }
pub reg EIFR @0x3C : bits(u8) { intf0: 1, intf1: 1, _: 6 } access w1c
pub reg PCICR @0x68 : bits(u8) { pcie0: 1, pcie1: 1, pcie2: 1, _: 5 }
pub reg PCIFR @0x3B : bits(u8) { pcif0: 1, pcif1: 1, pcif2: 1, _: 5 } access w1c
pub reg PCMSK0 @0x6B : bits(u8) { pcint0..pcint7: 1 }
pub reg PCMSK1 @0x6C : bits(u8) { pcint8..pcint14: 1, _: 1 }
pub reg PCMSK2 @0x6D : bits(u8) { pcint16..pcint23: 1 }

// hal.pcint's: the pins of `mask` on port B (PCINT0..7, PCMSK0) raise
// PCINT0, or no longer do.
pub fn pcint_on(mask: u8) {
    PCMSK0 = PCMSK0 | mask
    PCICR.pcie0 = 1
}
pub fn pcint_off(mask: u8) { PCMSK0 = PCMSK0 & ~mask }

// ---- system --------------------------------------------------------------------

// sm: sleep mode (0 idle, 1 ADC noise reduction, 2 power-down,
// 3 power-save, 6 standby, 7 extended standby).
// Three bytes of I/O space with no function of their own (GPIOR0 within
// sbi's reach); the micro executor's events live there (docs/exec.md §3).
pub reg GPIOR0 @0x3E : bits(u8) { b0..b7: 1 }
pub reg GPIOR1 @0x4A : bits(u8) { b0..b7: 1 }
pub reg GPIOR2 @0x4B : bits(u8) { b0..b7: 1 }
pub reg SMCR @0x53 : bits(u8) { se: 1, sm: 3, _: 4 }
pub reg MCUCR @0x55 : bits(u8) { ivce: 1, ivsel: 1, _: 2, pud: 1, bodse: 1, bods: 1, _: 1 }
// Reset flags, cleared by writing 0.
pub reg MCUSR @0x54 : bits(u8) { porf: 1, extrf: 1, borf: 1, wdrf: 1, _: 4 }
pub reg WDTCSR @0x60 : bits(u8) { wdp: 3, wde: 1, wdce: 1, wdp3: 1, wdie: 1, wdif: 1 } access { wdif: w1c }

// ---- USART0 --------------------------------------------------------------------

// RXC0 and UDRE0 follow the buffers; FE0, DOR0 and UPE0 describe the byte
// in UDR0; TXC0 is a flag. A register resets to 0 unless #[reset(V)] gives
// its value (docs/manifest.md §15; MCUSR's is the cause of the reset).
#[reset(0x20)]
pub reg UCSR0A @0xC0 : bits(u8) { mpcm0: 1, u2x0: 1, upe0: 1, dor0: 1, fe0: 1, udre0: 1, txc0: 1, rxc0: 1 } access { upe0: ro, dor0: ro, fe0: ro, udre0: ro, txc0: w1c, rxc0: ro }
pub reg UCSR0B @0xC1 : bits(u8) { txb80: 1, rxb80: 1, ucsz02: 1, txen0: 1, rxen0: 1, udrie0: 1, txcie0: 1, rxcie0: 1 } access { rxb80: ro }
#[reset(0x06)]
pub reg UCSR0C @0xC2 : bits(u8) { ucpol0: 1, ucsz0: 2, usbs0: 1, upm0: 2, umsel0: 2 }
pub reg UBRR0 @0xC4 : bits(u16) { ubrr0: 12, _: 4 }
pub reg UDR0 @0xC6 : u8

// ---- SPI -----------------------------------------------------------------------

pub reg SPCR @0x4C : bits(u8) { spr: 2, cpha: 1, cpol: 1, mstr: 1, dord: 1, spe: 1, spie: 1 }
// SPIF and WCOL clear when SPSR is read and then SPDR is accessed.
pub reg SPSR @0x4D : bits(u8) { spi2x: 1, _: 5, wcol: 1, spif: 1 } access { wcol: ro, spif: ro }
pub reg SPDR @0x4E : u8

// ---- two-wire interface ------------------------------------------------------------

pub reg TWBR @0xB8 : u8
#[reset(0xF8)]
pub reg TWSR @0xB9 : bits(u8) { twps: 2, _: 1, tws: 5 } access { tws: ro }
#[reset(0xFE)]
pub reg TWAR @0xBA : bits(u8) { twgce: 1, twa: 7 }
#[reset(0xFF)]
pub reg TWDR @0xBB : u8
// TWINT is a flag: writing 1 clears it and starts the next operation.
pub reg TWCR @0xBC : bits(u8) { twie: 1, _: 1, twen: 1, twwc: 1, twsto: 1, twsta: 1, twea: 1, twint: 1 } access { twwc: ro, twint: w1c }

// ---- what enables each interrupt ---------------------------------------------

// The registers of the peripherals Phase 1 has no driver for, declared for
// their interrupt enables (datasheet 18.11, 23.3.2, 24.9.2, 8.6.3, 27.9.1):
// EEPE, ADSC and SPMEN clear themselves, the interrupt
// flags (ACI, ADIF) are cleared by writing a one.
pub reg TIMSK2 @0x70 : bits(u8) { toie2: 1, ocie2a: 1, ocie2b: 1, _: 5 }
pub reg EECR @0x3F : bits(u8) { eere: 1, eepe: 1, eempe: 1, eerie: 1, eepm: 2, _: 2 }
pub reg ACSR @0x50 : bits(u8) { acis: 2, acic: 1, acie: 1, aci: 1, aco: 1, acbg: 1, acd: 1 } access { aci: w1c, aco: ro }
pub reg ADCSRA @0x7A : bits(u8) { adps: 3, adie: 1, adif: 1, adate: 1, adsc: 1, aden: 1 } access { adif: w1c }
pub reg SPMCSR @0x57 : bits(u8) { spmen: 1, pgers: 1, pgwrt: 1, blbset: 1, rwwsre: 1, sigrd: 1, rwwsb: 1, spmie: 1 } access { rwwsb: ro }

// The field that turns on each vector's interrupt (docs/manifest.md §12).
pub const ENABLES: [Enable; 25] = [
    Enable { vector: "INT0", reg: "EIMSK", field: "int0" },
    Enable { vector: "INT1", reg: "EIMSK", field: "int1" },
    Enable { vector: "PCINT0", reg: "PCICR", field: "pcie0" },
    Enable { vector: "PCINT1", reg: "PCICR", field: "pcie1" },
    Enable { vector: "PCINT2", reg: "PCICR", field: "pcie2" },
    Enable { vector: "WDT", reg: "WDTCSR", field: "wdie" },
    Enable { vector: "TIMER2_COMPA", reg: "TIMSK2", field: "ocie2a" },
    Enable { vector: "TIMER2_COMPB", reg: "TIMSK2", field: "ocie2b" },
    Enable { vector: "TIMER2_OVF", reg: "TIMSK2", field: "toie2" },
    Enable { vector: "TIMER1_CAPT", reg: "TIMSK1", field: "icie1" },
    Enable { vector: "TIMER1_COMPA", reg: "TIMSK1", field: "ocie1a" },
    Enable { vector: "TIMER1_COMPB", reg: "TIMSK1", field: "ocie1b" },
    Enable { vector: "TIMER1_OVF", reg: "TIMSK1", field: "toie1" },
    Enable { vector: "TIMER0_COMPA", reg: "TIMSK0", field: "ocie0a" },
    Enable { vector: "TIMER0_COMPB", reg: "TIMSK0", field: "ocie0b" },
    Enable { vector: "TIMER0_OVF", reg: "TIMSK0", field: "toie0" },
    Enable { vector: "SPI_STC", reg: "SPCR", field: "spie" },
    Enable { vector: "USART_RX", reg: "UCSR0B", field: "rxcie0" },
    Enable { vector: "USART_UDRE", reg: "UCSR0B", field: "udrie0" },
    Enable { vector: "USART_TX", reg: "UCSR0B", field: "txcie0" },
    Enable { vector: "ADC", reg: "ADCSRA", field: "adie" },
    Enable { vector: "EE_READY", reg: "EECR", field: "eerie" },
    Enable { vector: "ANALOG_COMP", reg: "ACSR", field: "acie" },
    Enable { vector: "TWI", reg: "TWCR", field: "twie" },
    Enable { vector: "SPM_READY", reg: "SPMCSR", field: "spmie" },
]

// ---- the registers by what they do (docs/manifest.md §14) ----------------------

pub const SYSTEM: System = System {
    reset_flags: "MCUSR",
    watchdog: "WDTCSR",
    sleep: "SMCR",
    pull_ups: "MCUCR",
    int_sense: "EICRA",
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

// Timer/Counter1, 16 bits, on TIMER0's prescaler: the cpu engine's isr mode
// runs its programs from compare A and B (docs/program.md §17.11).
pub const TIMER1: Timer16 = Timer16 {
    control_a: "TCCR1A",
    control_b: "TCCR1B",
    count: "TCNT1",
    compare_a: "OCR1A",
    compare_b: "OCR1B",
    overflow: "TIMER1_OVF",
    match_a: "TIMER1_COMPA",
    match_b: "TIMER1_COMPB",
}

pub const PIN_CHANGES: [PinChange; 3] = [
    PinChange { vector: "PCINT0", mask: "PCMSK0" },
    PinChange { vector: "PCINT1", mask: "PCMSK1" },
    PinChange { vector: "PCINT2", mask: "PCMSK2" },
]

// USART0: TXD is PD1, the Uno's D1, wired to its USB-serial bridge.
pub const USARTS: [Usart; 1] = [
    Usart { control_a: "UCSR0A", control_b: "UCSR0B", control_c: "UCSR0C", baud: "UBRR0", data: "UDR0", tx: PD1 },
]

// The field each vector's pending interrupt sets (the ones the simulator
// models).
pub const FLAGS: [Enable; 12] = [
    Enable { vector: "INT0", reg: "EIFR", field: "intf0" },
    Enable { vector: "INT1", reg: "EIFR", field: "intf1" },
    Enable { vector: "PCINT0", reg: "PCIFR", field: "pcif0" },
    Enable { vector: "PCINT1", reg: "PCIFR", field: "pcif1" },
    Enable { vector: "PCINT2", reg: "PCIFR", field: "pcif2" },
    Enable { vector: "TIMER0_OVF", reg: "TIFR0", field: "tov0" },
    Enable { vector: "TIMER0_COMPA", reg: "TIFR0", field: "ocf0a" },
    Enable { vector: "TIMER0_COMPB", reg: "TIFR0", field: "ocf0b" },
    Enable { vector: "TIMER1_OVF", reg: "TIFR1", field: "tov1" },
    Enable { vector: "TIMER1_COMPA", reg: "TIFR1", field: "ocf1a" },
    Enable { vector: "TIMER1_COMPB", reg: "TIFR1", field: "ocf1b" },
    Enable { vector: "WDT", reg: "WDTCSR", field: "wdif" },
]

// ---- the capability set ------------------------------------------------------

// The default executor (docs/exec.md §14.1): the micro one, although CAPS
// has datastacks: on 2 KB of RAM and with Phase 1's sizes, a program asks
// for the full executor with [std] exec = "full".
pub const EXEC: Exec = Exec.Micro

// The capability set (docs/manifest.md §17): 2 KB of RAM leaves room for
// data stacks, 32 KB of flash for the soft f32 and f64 routines, and the
// core runs from uncached flash, so cycle counts are exact. Tier 1.
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: false,
    exact_timing: true,
    datastacks: true,
    dma: false,
    cores: 1,
    programs: "",
    radio: false,
    usb: false,
}
