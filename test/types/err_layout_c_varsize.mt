// mote: check
// error@+1: field 'body' has variable size; layout c allows fixed-size fields only
struct R c { len: u8, body: [u8] }
