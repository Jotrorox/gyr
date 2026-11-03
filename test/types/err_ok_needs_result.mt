// mote: check
enum E { Bad, Worse }

fn f() -> Option<u8> {
    // error@+1: expected Option<u8>, found Result<u8, {unknown}>
    Ok(1 as u8)
}
