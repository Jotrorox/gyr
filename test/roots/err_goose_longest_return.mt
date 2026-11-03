// mote: check
// longest of a parameter and a local cannot be returned.
fn longest(a: &[u8], b: &[u8]) -> &[u8] {
    if a.len() >= b.len() { a } else { b }
}

fn wrap(a: &[u8]) -> &[u8] {
    let mine: [u8; 2] = [1, 2]
    // error@+1: cannot return a reference to local 'mine' from 'wrap': it ends when 'wrap' returns
    longest(a, &mine)
}
