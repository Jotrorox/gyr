// mote: check
// A generic enum in the variable mode (docs/enums.md §1): Val<u16>.. is
// its own type, laid out per its arguments.
enum Val<T> { One(T), Two(T, T), Nil }

fn sum(xs: &[Val<u16>..]) -> u16 {
    var t: u16 = 0
    for v in xs {
        match v {
            Val.One(a) => {
                t += a
            }
            Val.Two(a, b) => {
                t += a + b
            }
            Val.Nil => {}
        }
    }
    t
}

fn main() {
    var vs: [Val<u16>..; ..16] = [Val.One(1), Val.Two(2, 3), Val.Nil]
    var bs: [Val<u8>..; ..16] = [Val.Two(2, 3)]
    let t = sum(&vs) + bs.byte_len() as u16
}
