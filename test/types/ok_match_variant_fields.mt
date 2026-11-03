// mote: check
// Struct-like variant payloads are matched by field name.
enum Ev { Key { code: u8, down: bool }, Idle }

fn f(e: Ev) -> u8 {
    match e {
        Ev.Key { down: true, .. } => 0,
        Ev.Key { down: false, code } => code,
        Ev.Idle => 2,
    }
}
