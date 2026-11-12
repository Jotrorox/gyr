// mote: check --target attiny85
// What the checker refuses in a log call (docs/fmt.md §3).
use fmt
use hal.uart

struct S { a: u8 }

fn get(l: &mut fmt.Log<uart.SoftTx<9600>>) -> &mut fmt.Log<uart.SoftTx<9600>> { l }

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    let n: u16 = 7
    let w: usize = 3
    let s = S { a: 1 }
    let f = "x"
    log.info("{} and {}", n) // error@+0: the format string has 2 placeholders, and the call gives 1 argument
    log.info(f) // error@+0: a log call's first argument is its format string, a string literal, as in info("t = {}", t)
    log.info("{}", 5) // error@+0: the type of log argument 1 is not known: give it one, as in (5 as u16)
    log.info("{}", w) // error@+0: log argument 1 is usize; a record carries u8 .. u64, i8 .. i64, bool and q<I,F> of 8, 16 or 32 bits
    log.info("{}", s) // error@+0: log argument 1 is S; a record carries u8 .. u64, i8 .. i64, bool and q<I,F> of 8, 16 or 32 bits
    log.info("{:d}", n) // error@+0: '{' at byte 0 of the format string starts no placeholder: write {}, {:x}, {:X} or {:b}, and {{ for a brace
    log.info("a } b") // error@+0: a lone '}' at byte 2 of the format string: write }} for a brace
    get(&mut log).info("x") // error@+0: log through a variable or a field: the call writes to the logger once per argument
    log.info("{{ok}} \u{7b}")
    loop {}
}
