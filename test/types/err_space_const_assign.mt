// mote: check
const TABLE: [u8; 4] in flash = [1, 2, 3, 4]

fn f() {
    // error@+1: cannot assign to 'TABLE': it lives in flash, which is read-only
    TABLE[0] = 9
}
