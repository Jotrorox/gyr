// mote: check
async fn f(x: u8) -> u8 {
    // error@+1: 'await' needs a future, found u8
    await x
}
