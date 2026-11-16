// mote: check
// A format string is checked when the program is (docs/fmt.md §9.2): what
// is no placeholder is an error that says where, and the buffer formatter
// has {} alone.
use fmt

fn main() {
    var b: [u8; 16] = [0; 16]
    let v: u16 = 7
    // error@+1: '{' at byte 4 of the format string starts no placeholder: write {}, {:x}, {:X} or {:b}, and {{ for a brace
    let a = fmt.write(&mut b, "seq {v}", v)
    // error@+1: a lone '}' at byte 2 of the format string: write }} for a brace
    let c = fmt.write(&mut b, "a } b")
    // error@+1: the buffer formatter has {} only: {:x} is the log's, which the host prints (docs/fmt.md §9)
    let d = fmt.write(&mut b, "{:x}", v)
    // error@+1: fmt.write takes a format string here, a string literal, then its arguments, as in write(…, "t = {}", t)
    let e = fmt.write(&mut b, v)
    // error@+1: fmt.text takes a format string here, a string literal, then its arguments, as in text(…, "t = {}", t)
    let f: fmt.Text<8> = fmt.text()
}
