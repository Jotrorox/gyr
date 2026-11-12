// mote: check
// A payload field of alignment 1 on every target may be borrowed
// (docs/enums.md §5): a u8, a byte array, a wire struct.
struct Rgb wire { r: u8, g: u8, b: u16 }
enum Cmd { Set(u8), Fill([u8; 4]), Paint(Rgb), Stop }

fn bump(b: &mut u8) {
    b = b +% 1
}

fn clear(bytes: &mut [u8; 4]) {
    for i in 0..4 {
        bytes[i] = 0
    }
}

fn dim(c: &mut Rgb) {
    c.b = 0
}

fn main() {
    var cmds: [Cmd..; ..32] = [Cmd.Set(1), Cmd.Fill([1, 2, 3, 4]), Cmd.Paint(Rgb { r: 1, g: 2, b: 3 })]
    for c in &mut cmds {
        match c {
            Cmd.Set(v) => bump(&mut v),
            Cmd.Fill(bytes) => clear(&mut bytes),
            Cmd.Paint(rgb) => dim(&mut rgb),
            Cmd.Stop => {}
        }
    }
}
