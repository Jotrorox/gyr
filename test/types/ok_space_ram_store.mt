// mote: check
// Stores into RAM through &mut and into static vars.
static var counter: u8 = 0
fn put(b: &mut [u8; 4]) { b[0] = 1 }
fn put_ram(b: &mut ram [u8]) { b[1] = 2 }
fn f() {
    var buf: [u8; 4] = [0; 4]
    put(&mut buf)
    put_ram(&mut buf)
    counter +%= 1
}
