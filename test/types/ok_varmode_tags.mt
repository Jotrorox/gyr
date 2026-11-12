// mote: check --layout
// An enum without payloads in the variable mode is one byte a value; its
// tags may be any values up to 255 (docs/enums.md §2).
enum Op { Nop = 1, Jump = 7, Halt = 255 }

static var ops: [Op..; ..16] = []

fn halts() -> u8 {
    var n: u8 = 0
    for o in &ops {
        match o {
            Op.Halt => {
                n += 1
            }
            _ => {}
        }
    }
    n
}
