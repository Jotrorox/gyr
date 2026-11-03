// mote: check
// error@+1: flash is read-only; a 'static var' cannot live in flash
static var table: [u8; 2] in flash = [0, 0]
