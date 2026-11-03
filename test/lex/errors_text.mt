// mote: lex
let s = "a\qb"   // error@2: unknown escape '\q'
let s = "\x80"   // error@3: \x above 7f in a string; use \u{...} or a b"..." string
let s = "\u{d800}"  // error@4: invalid unicode escape
let s = b"\u{41}"   // error@5: \u{...} is only allowed in "..." strings
let s = b"é"     // error@6: non-ASCII byte in byte string; use \x
let s = "\xZ1"   // error@7: \x needs two hexadecimal digits
let c = b''      // error@8: empty byte literal
let c = b'ab'    // error@9: byte literal holds more than one byte
let c = 'a'      // error@10: unexpected character '''; a byte is written b'x'
let é = 1        // error@11: non-ASCII character outside a string or comment
let c = `d`      // error@12: unexpected character '`' // error@12: unexpected character '`'
// error@+1: unterminated byte literal
let c = b'x
// error@+1: unterminated string literal
let s = "never closed
