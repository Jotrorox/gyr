// mote: check
// A stream shifts 1 to its width of bits.
program p {
    in tx: u8 shift left 9 // error@+0: a u8 stream shifts 1 to 8 bits
    loop { wait 1 }
}
