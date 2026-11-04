// mote: check
// spawn's Ok value is a handle to await; select polls futures.
async fn read() -> u8 { 1 }

async fn worker() -> u8 { 7 }
async fn main() {
    if let Ok(h) = spawn worker() {
        let r = await h
    }
    select {
        a = read() => {}
        b = worker() => {}
    }
}
