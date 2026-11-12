// mote: check
// A `return … from` leaves the frame it is in: an affine value still
// owned there is dropped, as at a plain return.
enum E { Bad }
affine struct Tok { n: u8 }
fn close(t: Tok) -> u8 {
    let Tok { n } = t
    n
}
fn step(x: u8) -> u8 {
    let t = Tok { n: x }
    if x == 0 {
        // error@+1: returning here while 't' still holds an affine Tok; consume it first
        return E.Bad from load
    }
    close(t)
}
fn load(x: u8) -> Result<u8, E> { Ok(step(x)) }
