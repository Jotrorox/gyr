// mote: check --host macos-aarch64
// Any move of an Mmap ends its slices (docs/os.md §9, docs/roots.md §5),
// not only unmap's: bound to another name, the map could be unmapped
// through that name where root inference would not see it, so the slice
// of the first name ends at the move.
use os.file
use os.mmap

fn main() -> u8 {
    let f = file.open("/etc/hosts").unwrap()
    let m = mmap.map(&f).unwrap()
    file.close(f).unwrap()
    let b = mmap.bytes(&m)
    let n = m
    mmap.unmap(n).unwrap()
    // error@+1: 'b' is used after local 'm' was moved on line 14, which ends the references into it
    b[0]
}
