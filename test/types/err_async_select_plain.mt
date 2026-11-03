// mote: check
async fn read() -> u8 { 1 }

fn f() {
    // error@+1: 'select' is only allowed in an async fn
    select {
        a = read() => {}
    }
}
