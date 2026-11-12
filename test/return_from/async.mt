// mote: size --sim --target attiny85
// An async target (docs/calls.md §5): serve is a task's state machine,
// its chain plain functions inside it; async.run.sim expects out = 3 +
// 100 (the second call returns Bad from serve).
enum E { Bad }
static var out: u8 = 0
static var two: u8 = 2
fn check(x: u8) -> u8 {
    if x == 0 {
        return E.Bad from serve
    }
    x
}
async fn serve(x: u8) -> Result<u8, E> {
    Ok(check(x) + check(x - 1))
}
async fn main() {
    match await serve(two) {
        Ok(v) => { out = v }
        Err(_) => { out = 99 }
    }
    match await serve(two - 1) {
        Ok(v) => { out = out + v }
        Err(_) => { out = out + 100 }
    }
}
