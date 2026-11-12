// mote: check
// A call into a chain may return early, as '?' may (docs/calls.md §5):
// an affine value still owned at the call, in the target or in a frame
// the return passes through, would be dropped, so it is refused with the
// call named. Consumed before the call, it is fine.
enum E { Bad }

affine struct Tok {
    n: u8,
}

fn close(t: Tok) -> u8 {
    let Tok { n } = t
    n
}

fn step(x: u8) -> u8 {
    if x == 0 {
        return E.Bad from run
    }
    x
}

fn mid(x: u8) -> u8 {
    let t = Tok { n: x }
    // error@+1: 'step' may return from 'run' while 't' still holds an affine Tok; consume it first
    let y = step(x)
    close(t) + y
}

fn run(x: u8) -> Result<u8, E> {
    let t = Tok { n: x }
    // error@+1: 'mid' may return from 'run' while 't' still holds an affine Tok; consume it first
    let y = mid(x)
    let u = Tok { n: y }
    let z = close(u)
    Ok(close(t) + step(z))
}

fn main() {
    let r = run(1)
}
