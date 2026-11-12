// mote: check
// PROG_MAX_STREAMS streams.
program p {
    in a: u8
    in b: u8
    out c: u8
    out d: u8
    out e: u8 // error@+0: a program has at most PROG_MAX_STREAMS = 4 streams
    loop { wait 1 }
}
