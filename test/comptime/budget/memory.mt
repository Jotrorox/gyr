// mote: check
// Values count against the memory budget, and so do files read.
// error@+1: comptime evaluation exceeded its memory budget of 65536 bytes; raise 'memory' under [comptime] in mote.toml
const BIG: [u8; 4096] = [0; 4096]
