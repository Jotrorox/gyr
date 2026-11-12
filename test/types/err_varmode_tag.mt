// mote: check
// The variable mode's tag is one byte (docs/enums.md §2).
enum Code { Small = 1, Large = 300 }

// error@+1: Code.. stores its tag in one byte, and Code.Large has the value 300
fn first(xs: &[Code..]) {}
