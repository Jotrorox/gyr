// mote: lex
let a = $b       // error@2: unexpected character '$'
// error@+1: unexpected character '`'
let c = `d`      // error@4: unexpected character '`'
