// mote: build --sim --target attiny85 --asm --debug
// The write hook's side table (docs/avr.md §9), printed after the listing
// by --debug: below the stack of each function main reaches (and of main
// itself, whose frame the startup placed), and the elements of `buf`
// beyond the length 0 that clear() set, from the clear to the push that
// may change the length again. hook.run.sim runs the program with a
// deliberately wrong table and shows the hook firing.
static var buf: [u8; ..8] = []
static var total: u16 = 0

fn add(x: u8) {
    total = total +% x as u16
}

fn main() {
    buf.push(1)
    buf.push(2)
    add(buf[0])
    buf.clear()
    total = total +% 1
    buf.push(3)
    add(buf[0])
}
