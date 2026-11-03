// mote: check
// error@+1: layout wire cannot hold a plain reference; use a relative link such as &<u16> T
struct W wire { p: &u8 }
