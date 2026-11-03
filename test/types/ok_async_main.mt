// mote: check
// The executor runs async main; tasks get arguments.
async fn read() -> u8 { 0 }
async fn blink(n: u8) {}
async fn main() {
    spawn blink(3)
    loop {
        let b = await read()
        if b == 0 { continue }
    }
}
