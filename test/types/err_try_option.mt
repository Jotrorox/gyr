// mote: check
enum E { Bad, Worse }

fn f(o: Option<u8>) -> Result<u8, E> {
    // error@+1: '?' applies to a Result; turn the Option into one with .ok_or(e)
    let v = o?
    Ok(v)
}
