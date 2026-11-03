// mote: check
// error@+1: unknown memory space 'rom'; expected flash, ram, eeprom or mapped
fn f(x: &rom u8) {}
