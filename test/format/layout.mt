// mote: fmt -o -
// mote fmt's one style (docs/tools.md §4), on a file laid out badly on
// purpose. Indentation becomes four spaces a level, the spacing inside a
// line the printer's, runs of blank lines one, and the blank lines after
// an opening brace and before a closing one go. The source's line breaks
// stay: a one-line block stays on one line, a broken list stays broken,
// each element where it was, with a trailing comma when its closer is on
// a line of its own. Every comment is kept where it was.



use hal.{gpio,
  power}   // a trailing comment keeps its column

#[intrinsic]   pub fn cli()

pub struct Pair{a:u8,b:u8}

pub struct Wide {
  pub lo: u8,

    pub hi: u8   // no comma before the closer: one is added
}

enum Level{Low,High}

reg R @0x38 : bits(u8) { b0..b5: 1, _: 2 }

fn sum(p:Pair)->u16{ (p.a as u16)+(p.b as u16) }

fn long_signature(first: u8, second: u8)
        -> u16 {
    let total = first as u16 +
            second as u16
    total
}

fn arms(l: Level) -> u8 {

    // before the match
    let x = match l {
        Level.Low => { 1 },
        Level.High => 2
    }
    var n = 0; n = n + x
    n = n + 1;   // a `;` that ends a line goes
    if n > 1 { n = 1 } else {
        n = 2
    }
    n
}

fn empty() {
    // nothing here yet
}

fn notes() -> u8 { // after the brace
    let a = 1 // after a statement


    // before the closer, after a blank line
    a
    // and the last
}

const TABLE: [u8; 6] = [1, 2, 3,
          4, 5, 6]

fn main() -> never {
    let led = gpio.pin(PB1).output()    // the LED
    loop {
        led.toggle()
    }
}
// the end
