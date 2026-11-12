// mote: check
// Header names are unique.
program p {
    out data: 1 pin
    in data: u8 // error@+0: duplicate definition of 'data'
    loop { wait 1 }
}
