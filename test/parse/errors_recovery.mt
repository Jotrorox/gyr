// mote: parse
// Recovery paths beyond the ten common mistakes: errors inside multi-line
// brackets, inside nested blocks and lists, and unbalanced braces.

// error@+1: unknown layout 'big'; expected c, wire, gpu or packed
struct S big { a: u8 }

struct T {
    // error@+1: expected ':' and the field type, found identifier 'u8'
    a u8,
    b: u8,
    // error@+1: expected ',' or end of line after a field, found ';'
    c: u8; d: u8
}

fn g() {
    // error@+1: expected a type, found '='
    let a: = 5
    // An error inside a multi-line call skips the whole call.
    let b = call(
        1,
        // error@+1: expected an expression, found '*'
        2 + * 3,
        3,
    )
    // error@+1: Mote has no '?:' operator; write 'if c { a } else { b }'
    let c = a ? b : c
    // error@+1: expected '{' after the if condition, found 'return'
    if a return
    if a {
        // Nested blocks recover on their own.
        // error@+1: Mote has no '--' operator; write '-= 1'
        b--
        // error@+1: expected an expression, found '}'
        let d = }
    let e = [1, 2
    // error@-1: '[' is never closed
}

// error@+1: '{' is never closed
fn h() {
    let x = 1

fn k() {}

// error@+1: unexpected '}' with no '{' open
}

// error@+1: expected an item (fn, struct, enum, const, ...), found identifier 'x'
x = 1
fn last() {}
