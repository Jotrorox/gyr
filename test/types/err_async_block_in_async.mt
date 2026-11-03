// mote: check
async fn read() -> u8 { 1 }

async fn f() -> u8 {
    // error@+1: '.block()' spins in place; in an async fn write 'await' instead
    read().block()
}
