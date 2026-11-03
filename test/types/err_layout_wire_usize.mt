// mote: check
// error@+1: field 'n' has type usize, whose size depends on the target; layout wire does not allow it
struct W wire { n: usize }
