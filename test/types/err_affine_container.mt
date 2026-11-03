// mote: check
affine struct File { fd: i32 }
// error@+1: field 'f' holds affine File, so struct 'Holder' must be declared affine
struct Holder { f: File }
