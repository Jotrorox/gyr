// mote: lex
// Every token kind at least once. Keep in sync with src/lex.h.
use hal.{gpio, timer}
pub const BAUD: u32 = 115_200
const MASK: u16 = 0xFF_00 | 0b1010_0101 | 0
static shared var buf: [u8; >..] = []
affine struct File { fd: i32, tag: &<u16> Node, next: ?&Node, q: [u8; >..<] }
enum Shape { Circle { r: q<8,8> }, Dot }
type Byte = u8
trait Sink { async fn put(&mut self, b: u8) -> u8 }
extern "C" fn puts(s: &[u8]) -> i32

#[isr(TIMER0_OVF, budget = 40.cycles())]
fn tick() { ticks.add(1) }

async fn main() -> never {
    let v = 3.3.v()
    var x: u8 = undefined
    x = comptime (BAUD / 16 - 1) as u8
    x += 1; x -= 1; x *= 2; x /= 2; x %= 3
    x +%= 1
    x -%= 1
    x *%= 2
    x <<= 1
    x >>= 1
    x &= 0x0f
    x |= 1
    x ^= 2
    let y = x +% 1 -% 2 *% 3
    let z = x +? 1 -? 2 *? 3
    let w = (x << 2) >> 1 & ~x ^ x | !true
    if x == 1 && x != 2 || x <= 3 && x >= 4 || x < 5 || x > 6 { return }
    for i in 0..10 { continue }
    while false { break }
    match v { Some(n) => n, _ => 0 }
    loop {
        let b = await rx.read()
        if b == b'\n' { return Ok(b) } else { spawn blink(); await tx.write(b"line\t\x00\n") }
        let s = "caf\u{e9} \"quoted\" \\ caf\x41"
        rx.read()?
    }
    select { _ = timer.after(1.h()) => log.info("alive") }
    return Error.BadAge from load
    reg PORTB @ 0x18 : bits(u8) { pb0..pb5: 1 }
    core hp { asm { nop } }
    program ws2812 { clock 8.mhz() }
    shader particles { uniform frame: Frame }
    let t = pair.0.1 + 12.5 * 0.016 / 2 % 1
}
// error@+1: 'defer' is a reserved keyword
defer
// error@+1: 'dyn' is a reserved keyword
dyn
// error@+1: 'impl' is a reserved keyword
impl
// error@+1: 'mesh' is a reserved keyword
mesh
// error@+1: 'move' is a reserved keyword
move
// error@+1: 'raygen' is a reserved keyword
raygen
// error@+1: 'union' is a reserved keyword
union
// error@+1: 'unsafe' is a reserved keyword
unsafe
// error@+1: 'where' is a reserved keyword
where
// error@+1: 'yield' is a reserved keyword
yield
// error@+1: unexpected character '$'
$
