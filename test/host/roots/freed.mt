// mote: check --host macos-aarch64
// A reference that outlives the growing array it points into (docs/host.md
// §13.3): root inference refuses the block's value (S3, docs/roots.md §3).
// Built with --no-root-check and --check-roots, the store through r comes
// after the block reset its data stack's top: the extent of 'ys' is not
// known out of its scope, and the check of what is live finds the bytes
// above the top, freed, as the simulator's write hook would (docs/stacks.md
// §7).
fn main() -> u8 {
    var keep: u32 = 0
    // error@+3: this block's value refers to local 'ys', which ends with the block
    let r = {
        var ys: [u32; >..] = [1, 2, 3]
        &mut ys[1]
    }
    r = 9
    keep = keep + 1
    keep as u8
}
