// ATmega328P (the Arduino Uno's part), from the Atmel datasheet 7810.
// Written the same way as hal.devices.attiny85: the memory map, the
// vectors, the pin interrupts, the pins, and the registers of the ports,
// timers 0 and 1, the external and pin change interrupts, sleep, the
// watchdog, and the serial blocks (USART0, SPI, TWI).
//
// Register addresses are data addresses. Registers at 0x60 and above are
// extended I/O: only lds and sts reach them, which DEVICE.io states.
// Fields are listed from bit 0 up; _ is reserved space, written as 0.

use hal.device.{Arch, Device, ExtInt, Io, Memory, Pin, Sense}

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

// ---- system --------------------------------------------------------------------

// sm: sleep mode (0 idle, 1 ADC noise reduction, 2 power-down,
// 3 power-save, 6 standby, 7 extended standby).
pub reg SMCR @0x53 : bits(u8) { se: 1, sm: 3, _: 4 }
pub reg MCUCR @0x55 : bits(u8) { ivce: 1, ivsel: 1, _: 2, pud: 1, bodse: 1, bods: 1, _: 1 }
// Reset flags, cleared by writing 0.
pub reg MCUSR @0x54 : bits(u8) { porf: 1, extrf: 1, borf: 1, wdrf: 1, _: 4 }
pub reg WDTCSR @0x60 : bits(u8) { wdp: 3, wde: 1, wdce: 1, wdp3: 1, wdie: 1, wdif: 1 } access { wdif: w1c }

// ---- USART0 --------------------------------------------------------------------

// RXC0 and UDRE0 follow the buffers; FE0, DOR0 and UPE0 describe the byte
// in UDR0; TXC0 is a flag.
pub reg UCSR0A @0xC0 : bits(u8) { mpcm0: 1, u2x0: 1, upe0: 1, dor0: 1, fe0: 1, udre0: 1, txc0: 1, rxc0: 1 } access { upe0: ro, dor0: ro, fe0: ro, udre0: ro, txc0: w1c, rxc0: ro }
pub reg UCSR0B @0xC1 : bits(u8) { txb80: 1, rxb80: 1, ucsz02: 1, txen0: 1, rxen0: 1, udrie0: 1, txcie0: 1, rxcie0: 1 } access { rxb80: ro }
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
pub reg TWSR @0xB9 : bits(u8) { twps: 2, _: 1, tws: 5 } access { tws: ro }
pub reg TWAR @0xBA : bits(u8) { twgce: 1, twa: 7 }
pub reg TWDR @0xBB : u8
// TWINT is a flag: writing 1 clears it and starts the next operation.
pub reg TWCR @0xBC : bits(u8) { twie: 1, _: 1, twen: 1, twwc: 1, twsto: 1, twsta: 1, twea: 1, twint: 1 } access { twwc: ro, twint: w1c }
