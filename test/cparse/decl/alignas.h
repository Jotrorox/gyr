// mote: cparse
// _Alignas and _Alignof (C11 6.7.5, 6.5.3.4), and <stdalign.h>'s names.
#include <stdalign.h>
struct a1 { char c; _Alignas(8) char d; };
struct a2 { char c; _Alignas(int) char d; };
struct a3 { alignas(4) char c; char d; };
struct a4 { char c; _Alignas(16) int i; };
extern int arr1[_Alignof(long long)];
extern int arr2[alignof(struct a1)];
extern int arr3[__alignof__(char)];
extern int arr4[_Alignof(struct a2)];
_Alignas(16) extern char buffer[32];
