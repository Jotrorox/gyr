// mote: cparse
// #pragma pack takes a power of two up to 16; pops below the bottom are
// ignored as GCC ignores them.
// error@+1: #pragma pack takes 1, 2, 4, 8 or 16
#pragma pack(3)
#pragma pack(pop)
// error@+1: #pragma pack takes 1, 2, 4, 8 or 16
#pragma pack(push, 32)
struct s { char a; int b; };
