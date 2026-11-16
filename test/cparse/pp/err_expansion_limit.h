// mote: cparse -E
// A replacement that doubles thirty times over would be 2^30 tokens: the
// limit on one macro's replacement is an error that names it.
#define D(x) x x
#define D4(x) D(D(D(D(x))))
#define D16(x) D4(D4(D4(D4(x))))
before
// error@+1: one macro's replacement has more than CPP_MAX_EXPANSION = 65536
D16(D16(a))
