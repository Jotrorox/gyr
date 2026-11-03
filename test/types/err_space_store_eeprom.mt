// mote: check
fn f(cfg: &mut eeprom [u8]) {
    // error@+1: cannot write through a &eeprom reference; write EEPROM with eeprom.write
    cfg[0] = 1
}
