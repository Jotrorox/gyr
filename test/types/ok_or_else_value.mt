// mote: check
// or_else works on any Result: the block gets the error (named, or it),
// and the value is Some(v) for Ok(v), None once the block has run.
enum E { Bad, Worse }

fn parse(b: u8) -> Result<u8, E> {
    if b < 10 { Ok(b) } else { Err(E.Bad) }
}

fn main() -> u8 {
    var errors: u8 = 0
    let a: Option<u8> = parse(3).or_else { errors +%= 1 }
    let b = parse(12).or_else { e =>
        match e {
            E.Bad => { errors +%= 1 }
            E.Worse => { errors +%= 2 }
        }
    }
    parse(4).or_else { if it == E.Worse { errors +%= 4 } }
    a.unwrap_or(0) +% b.unwrap_or(0) +% errors
}
