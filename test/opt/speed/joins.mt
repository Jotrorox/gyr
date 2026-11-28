// mote: ir --verify --after speed
// Round 3's passes over joins (docs/host.md §17): the walk's step after
// the match is copied into each arm (pass_taildup), and each arm that
// knows the tag steps by the variant's size as an immediate
// (pass_eqknown); the pushes on either side of a join keep the length in
// a register (pass_lenreg); and the Option a function passes to its own
// list walk is its word in a register (pass_niche_params).
enum Ev { Tick, Move { id: i32, dx: i16 }, Quit { id: i32, code: u8 } }

struct Cell { v: i32, next: ?&<u16> Cell }

static var K: u32 = 4

fn total(log: &[Ev..; >..]) -> i64 {
    var t: i64 = 0
    for e in log {
        t += match e {
            Ev.Tick => 1,
            Ev.Move { id, dx } => id as i64 + dx as i64,
            Ev.Quit { id, code } => id as i64 + code as i64,
        }
    }
    t
}

fn pushes(out: &mut [u32; >..], k: u32) {
    if k == 3 { out.push(k) }
    out.push(7)
}

#[recursive(max_depth = 32)]
fn chain(c: ?&Cell) -> i64 {
    match c {
        Some(n) => n.v as i64 +% chain(n.next),
        None => 0,
    }
}

fn main() -> u8 {
    var log: [Ev..; >..] = []
    log.push(Ev.Tick)
    log.push(Ev.Move { id: 3, dx: -1 })
    log.push(Ev.Quit { id: 1, code: 2 })
    var out: [u32; >..] = []
    pushes(&mut out, K)
    var cells: [Cell; >..] = []
    cells.push(Cell { v: 5, next: None })
    (total(&log) + out.len() as i64 + chain(Some(&cells[0]))) as u8
}
