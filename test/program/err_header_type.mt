// mote: check
// A stream carries unsigned words of 8, 16 or 32 bits.
program p {
    in tx: i16 // error@+0: a stream carries u8, u16 or u32, not i16
    loop { wait 1 }
}
