// mote: check
// comptime expressions in constants.
const F_CPU = 8000000
const BAUD = 9600
const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)
