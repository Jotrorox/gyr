// mote: check
async fn read() -> u8 { 1 }

fn f() -> u8 {
    // error@+1: 'await' is only allowed in an async fn; call .block() to wait here
    await read()
}
