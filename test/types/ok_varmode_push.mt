// mote: check
// push onto a sequential array takes any value of the fixed mode
// (docs/enums.md §3): a variant written out, or a value whose tag is
// tested; on [E..; ..N] it says whether it fit. clear() on [E..; ..N]
// and [E..; >..<]; is_empty, byte_len, to_bytes.
enum Msg { Ping, Data(u16), Pair(u8, u8) }

fn make(k: u8) -> Msg {
    if k == 0 {
        Msg.Ping
    } else {
        Msg.Data(k as u16)
    }
}

fn main() {
    var box: [Msg..; ..8] = []
    let fit: Option<()> = box.push(Msg.Pair(1, 2))
    _ = box.push(make(3))
    let m = Msg.Ping
    _ = box.push(m)
    let full = box.byte_len() == 8
    let image: [u8; 9] = box.to_bytes()
    box.clear()
    var log: [Msg..; >..<] = []
    log.push(make(1))
    log.push(Msg.Ping)
    log.clear()
    let empty = log.is_empty()
}
