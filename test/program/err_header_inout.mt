// mote: check
// A stream has one direction; inout is for pins.
program p {
    inout tx: u32 // error@+0: a stream is 'in' (from the CPU) or 'out' (to the CPU); 'inout' is for pins
    loop { wait 1 }
}
