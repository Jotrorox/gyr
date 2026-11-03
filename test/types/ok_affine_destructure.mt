// mote: check
// Destructuring consumes, in a let or a match.
affine struct File { fd: i32 }
fn fd_of(f: File) -> i32 {
    match f {
        File { fd } => fd,
    }
}
