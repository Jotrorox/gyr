// mote: lex
let a = $b       // error@2: unexpected character '$'
let n = 0x       // error@3: hexadecimal literal has no digits
let n = 0b102    // error@4: invalid character '2' in binary literal
let n = 12ab     // error@5: invalid character 'a' in integer literal
let n = 1__000   // error@6: '_' in a number must sit between two digits
let n = 1000_    // error@7: '_' in a number must sit between two digits
let n = 0x_FF    // error@8: '_' in a number must sit between two digits
let n = 18446744073709551616  // error@9: integer literal does not fit in 64 bits
let n = 18446744073709551615
let n = 1.5e3    // error@11: invalid character 'e' in decimal literal
