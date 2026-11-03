// mote: check --comptime
// Reading files at compile time. Paths are relative to the project (the
// directory of mote.toml); every file read is hashed into mote.lock.
struct Glyph wire { w: u8, bits: u16be }

const DATA: [u8] = comptime io.read_bytes("assets/data.bin")
const GREETING: Str = io.read("assets/greeting.txt")
const PINS: [[Str]] = io.read_csv("assets/pins.csv")
const GLYPHS: [Glyph] = comptime io.read_bytes("assets/glyphs.bin").as([Glyph])
const FIRST: Glyph = comptime io.read_bytes("assets/glyphs.bin")[0..3].as(Glyph)
const NOTE: Str = io.read("../shared/note.txt")
const AGAIN: [u8] = io.read_bytes("./assets/../assets/data.bin")
const SIZE: usize = io.read_bytes("assets/data.bin").len()
