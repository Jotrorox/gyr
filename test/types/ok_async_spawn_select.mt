// mote: check
// spawn gives a handle to await; select polls futures.
async fn read() -> u8 { 1 }

async fn worker() -> u8 { 7 }
async fn main() {
    let h = spawn worker()
    let r = await h
    select {
        a = read() => {}
        b = worker() => {}
    }
}
