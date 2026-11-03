// mote: check
// await then ? on an async Result.
enum E { Timeout }
async fn get() -> Result<u8, E> { Ok(1) }
async fn twice() -> Result<u8, E> {
    let a = await get()?
    let b = (await get())?
    Ok(a +% b)
}
