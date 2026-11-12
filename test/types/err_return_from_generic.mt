// mote: check
// A generic target is refused: the return cannot tell which instance's
// call is active, nor what type its value has.
enum E { Bad }
fn step(x: u8) -> u8 {
    // error@+1: 'return ... from' cannot name the generic function 'load': which instance is active is not known where it returns
    if x == 0 { return E.Bad from load }
    x
}
fn load<T>(x: T) -> Result<T, E> { Ok(x) }
