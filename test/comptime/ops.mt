// mote: check --comptime
// Integer semantics: exact widths, wrapping and checked operators,
// shifts that drop bits, casts that truncate, untyped literals.
const F_CPU = 8000000
const BAUD = 9600
const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)
const WRAP: u8 = comptime { let a: u8 = 250
    a +% 10 }
const WRAP_NEG: i8 = comptime { let a: i8 = -128
    a -% 1 }
const TRY_OK: Option<u8> = comptime { let a: u8 = 250
    a +? 5 }
const TRY_OVF: Option<u8> = comptime { let a: u8 = 250
    a +? 6 }
const SHL: u16 = comptime { let a: u16 = 0x8001
    a << 1 }
const SHR_NEG: i16 = comptime { let a: i16 = -16
    a >> 2 }
const TRUNC: u8 = 0x1234 as u8
const SIGN: i8 = 200 as i8
const WIDEN: u32 = (-1 as i8) as u32
const NOT: u8 = ~0x0F
const DIV: i16 = -7 / 2
const REM: i16 = -7 % 2
const BIG: u64 = 0xFFFF_FFFF_FFFF_FFFF
const MAX_I64: i64 = 9223372036854775807
const CMP: bool = BIG > 1
const BOOL_OPS: bool = (true && !false) || false
const MASK: u16 = 0xFF_00 | 0b1010_0101 | 0
