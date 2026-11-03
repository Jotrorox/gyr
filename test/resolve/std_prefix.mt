// mote: check --std ../../std --comptime
// `use std.crc16` names the standard library explicitly; the bare
// `use crc16` finds the same module when the project has none of that name.
use std.crc16
use crc16 as plain

const ONE: u16 = crc16.build_table(0x1021)[1]
const SAME: bool = crc16.build_table(0x1021)[255] == plain.build_table(0x1021)[255]
