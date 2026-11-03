// mote: parse
// A lexical error does not hide the syntax errors after it: the file is
// still parsed, and the parser says nothing more about the bad character.
fn f() -> u8 {
    // error@+1: unexpected character '$'
    let a = $b
    // error@+1: unexpected character '''; a byte is written b'x'
    let c = 'x'
    // error@+1: expected an expression, found ')'
    let z = )
    // error@+1: 'impl' is a reserved keyword
    let impl = 1
    // error@+2: expected an expression, found '}'
    let w = 2 +
}
