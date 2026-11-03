// mote: check
// await in async bodies, prefix or postfix.
async fn read() -> u8 { 1 }

async fn twice() -> u8 {
    let a = await read()
    let b = read().await
    a +% b
}
