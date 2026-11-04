// mote: ir --after lower --verify
// Statics carry their initial value, folded here from constant
// expressions (the comptime interpreter leaves statics alone); a static
// with no value (undefined) is zero-filled. Reads and writes go through
// `global` and the static's space.
struct Config { rate: u16, mode: u8, retry: Option<u8> }
enum Level { Low, High(u8) }
const BASE: u16 = 100

static var count: u32 = 0
static config: Config = Config { rate: BASE * 2, mode: 1 }
static var level: Level = Level.High(3)
static table: [i8; 4] = [-1, 0, 1, 2]
static var buffer: [u8; 8] = undefined
static var pending: Option<u16> = None
static pair: (u8, bool) = (7, true)
static var ring: [u8; 4] = [0; 4]

fn tick() -> u32 {
    count += 1
    count
}

fn rate() -> u16 { config.rate }

fn bump() {
    level = Level.Low
    buffer[0] = table[1] as u8
    pending = Some(3)
}
