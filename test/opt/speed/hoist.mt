// mote: ir --verify --after speed
// A remainder by a constant other than 0 and -1 cannot trap: LICM takes
// `f % 7` out of the loop (docs/host.md §17, step 2). A capacity array's
// length read twice with nothing between that may change it is one value
// (pass_cse). The loop's test of a byte against a constant falls through
// on its false edge (layout).
struct W { name: [u8; ..14] }

static var F: u32 = 9
static var N: u32 = 100

fn score(w: &W) -> u32 { w.name.len() as u32 + w.name[0] as u32 }

fn main() -> u8 {
    var w = W { name: [] }
    w.name.push(65).unwrap()
    var t: u32 = 0
    for i in 0..N {
        if (i % 13) as u8 == 3 { t +%= 2 }
        t +%= F % 7
    }
    (t +% score(&w)) as u8
}
