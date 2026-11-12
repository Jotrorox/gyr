// mote: check
// An async target (docs/calls.md §5): its chain is plain functions, so
// no await lies between the return and the target; awaiting the target
// is a call like any other.
enum E { Bad }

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
    let r = await serve(2)
}
