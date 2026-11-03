// mote: parse
// The ten most likely syntax mistakes. Each gives exactly one error, on its
// own line, and the parser recovers so the next one is reported too.

// 1. Glob import (the doc forbids them).
// error@+1: glob imports are not allowed; name each item, as in 'use a.{b, c}'
use drivers.*

// 2. Parameter without a type.
// error@+1: parameter 'a' has no type; write 'a: T'
fn f(a, b: u8) -> u8 {
    // 3. Rust's mutable binding.
    // error@+1: 'let mut' is not Mote; write 'var' for a mutable binding
    let mut x = 1
    // 4. C's increment.
    // error@+1: Mote has no '++' operator; write '+= 1'
    x++
    // 5. Missing initialiser.
    // error@+1: 'y' has no initial value; write '= undefined' to leave it uninitialised
    var y: u8
    // 6. Assignment in a condition.
    // error@+1: '=' assigns; use '==' to compare
    if x = 1 { y = 2 }
    // 7. for without in.
    // error@+1: expected 'in' after the loop variable, found integer literal
    for i 0..10 { y += i }
    // 8. Unclosed call.
    // error@+1: '(' is never closed
    let a = foo(1, 2
    // 9. Two statements on one line.
    // error@+1: expected end of line or ';' after the statement, found 'let'
    let c = 3 let d = 4
    // 10. Missing => in a match arm.
    match y {
        // error@+1: expected '=>' after the match pattern, found identifier 'n'
        Some(n) n,
        _ => 0,
    }
    y
}
