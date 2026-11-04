// mote: ir -v --after mconst
// What constant propagation folds (docs/passes.md §4), without a device:
// - an element of a constant table at a constant index (`pick` is only
//   ever called with 2, so its parameter is that constant, and its index
//   check, now on immediates, goes);
// - the tag of a constant enum and the payload of a constant Option, so a
//   match on them keeps one arm;
// - a `static` that is not `var` (SCALE), arithmetic on it, and a result
//   every `ret` of a function returns (`scaled` is always 101);
// - an overflow test on constants (`add_opt(200)` is always None);
// What it does not fold: a parameter given different constants (`twice`),
// a `static var` (`level`), and the calls themselves.
enum Mode { Off = 0, Slow = 4, Fast = 9 }

const TABLE: [u8; 4] = [10, 20, 30, 40]
const MODE: Mode = Mode.Fast
const LIMIT: Option<u8> = Some(9)
static SCALE: u16 = 300
static var level: u8 = 0

fn pick(i: usize) -> u8 { TABLE[i] }
fn twice(x: u8) -> u8 { x *% 2 }

fn mode_code() -> u8 {
    match MODE {
        Mode.Off => 0,
        Mode.Slow => 1,
        Mode.Fast => 2,
    }
}

fn limit() -> u8 { LIMIT.unwrap_or(0) }
fn scaled() -> u16 { SCALE / 3 + 1 }
fn add_opt(a: u8) -> Option<u8> { a +? 100 }
fn bump() -> u8 {
    level +%= 1
    level
}

fn main() -> never {
    let a = pick(2)
    let b = twice(3) +% twice(4)
    let c = mode_code() +% limit()
    let d = scaled() *% 2
    let e = add_opt(200)
    let f = bump()
    loop {}
}
