// mote: cparse
// Every arithmetic type specifier combination of C11 6.7.2p2, in the
// order the standard lists them.
typedef void t_void;
typedef char t_char;
typedef signed char t_schar;
typedef unsigned char t_uchar;
typedef short t_short;
typedef signed short t_short2;
typedef short int t_short3;
typedef signed short int t_short4;
typedef unsigned short t_ushort;
typedef unsigned short int t_ushort2;
typedef int t_int;
typedef signed t_int2;
typedef signed int t_int3;
typedef unsigned t_uint;
typedef unsigned int t_uint2;
typedef long t_long;
typedef signed long t_long2;
typedef long int t_long3;
typedef signed long int t_long4;
typedef unsigned long t_ulong;
typedef unsigned long int t_ulong2;
typedef long long t_llong;
typedef signed long long t_llong2;
typedef long long int t_llong3;
typedef signed long long int t_llong4;
typedef unsigned long long t_ullong;
typedef unsigned long long int t_ullong2;
typedef float t_float;
typedef double t_double;
typedef long double t_ldouble;
typedef _Bool t_bool;
/* the specifiers may come in any order (6.7.2p2) */
typedef int long unsigned t_ulong3;
typedef long unsigned long t_ullong3;
typedef int unsigned short t_ushort3;
typedef double long t_ldouble2;
typedef char unsigned t_uchar2;
