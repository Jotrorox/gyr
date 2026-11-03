// mote: check
async fn read() -> u8 { 1 }

fn f() -> u8 {
    // error@+1: expected u8, found Future<u8>
    read()
}
