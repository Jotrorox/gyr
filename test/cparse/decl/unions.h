// mote: cparse
// Unions (C11 6.7.2.1p16): every member at offset 0, the size that of
// the largest rounded up to the alignment.
union number { int i; float f; unsigned char bytes[4]; };
union mixed { char c; short s; long long ll; };
union odd { char bytes[5]; short s; };
union with_struct { struct { unsigned char lo, hi; } part; unsigned short whole; };
typedef union { void *p; unsigned long u; } word_t;
struct tagged_union {
	int tag;
	union { int i; double d; char *s; } value;
};
union of_unions { union number n; union mixed m; };
