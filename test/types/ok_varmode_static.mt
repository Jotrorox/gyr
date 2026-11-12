// mote: check
// A static sequential array starts empty and is filled at run time
// (docs/enums.md §3); a constant one is empty too.
enum Rec { Short(u8), Long(u32), End }

static var recs: [Rec..; ..64] = []
const NONE: [Rec..; ..4] = []

fn fill() {
    _ = recs.push(Rec.Short(1))
    _ = recs.push(Rec.Long(2))
    _ = recs.push(Rec.End)
    for r in &NONE {
        _ = recs.push(Rec.End)
    }
}
