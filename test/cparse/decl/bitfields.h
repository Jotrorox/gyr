// mote: cparse
// Bit-fields (C11 6.7.2.1p9-12): named and unnamed, of every integer
// type, a width of zero, _Bool and an enum as the type.
enum mode { M_A, M_B, M_C };
struct flags {
	unsigned ready : 1;
	unsigned error : 1;
	unsigned : 2;
	unsigned count : 4;
	unsigned wide : 24;
};
struct types {
	char c : 3;
	signed char sc : 3;
	unsigned char uc : 3;
	short s : 9;
	unsigned short us : 9;
	int i : 17;
	unsigned u : 17;
	long l : 20;
	unsigned long long ull : 40;
	_Bool b : 1;
	enum mode m : 2;
};
struct zero { unsigned a : 3; unsigned : 0; unsigned b : 3; };
struct mixed { char tag; unsigned bits : 4; int plain; unsigned more : 12; char last; };
union reg { unsigned raw; struct { unsigned lo : 16; unsigned hi : 16; } half; };
typedef unsigned int u32;
struct via_typedef { u32 a : 5, b : 6, c : 21; };
struct width_expr { unsigned a : sizeof(char) * 3; unsigned b : (M_C + 1); };
