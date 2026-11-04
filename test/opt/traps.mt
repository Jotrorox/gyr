// mote: size --traps --std ../../std --target attiny85
// mote size --traps (docs/passes.md §7; doc.pdf: "--traps every trap
// site"): every check the passes could not delete and every trap, one
// line each with its reason and function, sorted by position, then the
// totals per reason; and every .block(), which doc.pdf says "is reported
// by mote size". The listing is of the IR after async lowering.
use hal.timer

static var buf: [u8; 4] = [0, 0, 0, 0]

fn half(x: u8) -> Option<u8> { if x % 2 == 0 { Some(x / 2) } else { None } }

fn work(i: u8, d: u8, s: u8) -> u8 {
    let a = buf[i] + d
    let b = a / d
    let c = b << s
    c +% half(a).expect("even")
}

fn main() -> never {
    let k = PINB as u8
    timer.after(20.ms()).block()
    loop { buf[0] = work(k, k, k) }
}
