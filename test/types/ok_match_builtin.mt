// mote: check
// Option, Result and bool have two cases each.
enum E { Bad, Worse }

fn f(o: Option<u8>, r: Result<u8, E>, b: bool) -> u8 {
    let x = match o { Some(v) => v, None => 0 }
    let y = match r { Ok(v) => v, Err(_) => 0 }
    let z: u8 = match b { true => 1, false => 0 }
    x +% y +% z
}
